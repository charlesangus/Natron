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

#ifndef Gui_KernelCodeEdit_h
#define Gui_KernelCodeEdit_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>
#include <string>

#include <QFrame>
#include <QLabel>
#include <QList>
#include <QPair>
#include <QPointer>
#include <QString>
#include <QTextCursor>
#include <QVector>

#include "Engine/EngineFwd.h"
#include "Gui/GuiFwd.h"
#include "Gui/ScriptTextEdit.h"

class QKeyEvent;
class QTimer;
class QToolButton;
class QTreeWidget;

NATRON_NAMESPACE_ENTER

class KernelSignaturePopup;
class KernelSourceDiagnoser;
class KernelSyntaxHighlighter;
struct KernelCompletionSources;

/**
 * @brief The editor a kernel-code string knob shows in its panel: a line-numbered monospace code
 * editor with the animation, dirty and read-only states a string knob widget carries.
 *
 * Edits reach the knob only through editingFinished(), emitted on focus-out and Ctrl+Enter, never
 * while typing. The knob's value is pushed in with setCodeText().
 **/
class KernelCodeEdit
    : public LineNumberedPlainTextEdit {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON
    // Styled from the stylesheet exactly like AnimatingTextEdit.
    Q_PROPERTY(int animation READ getAnimation WRITE setAnimation)
    Q_PROPERTY(bool readOnlyNatron READ isReadOnlyNatron WRITE setReadOnlyNatron)
    Q_PROPERTY(bool dirty READ getDirty WRITE setDirty)

public:
    KernelCodeEdit(const KnobGuiPtr& knob,
                   QWidget* parent = 0);

    virtual ~KernelCodeEdit();

    int getAnimation() const
    {
        return _animation;
    }

    void setAnimation(int v);

    bool isReadOnlyNatron() const
    {
        return _readOnlyNatron;
    }

    void setReadOnlyNatron(bool ro);

    bool getDirty() const
    {
        return _dirty;
    }

    void setDirty(bool b);

    /**
     * @brief Replaces the text with the knob's value without raising editingFinished(). Does nothing
     * when the text is already equal, so the cursor and scroll position survive a commit's own echo.
     **/
    void setCodeText(const QString& text);

    /**
     * @brief Takes source's text as setCodeText() does without diagnosing it, and shows source's
     * error mark when source diagnosed that text.
     **/
    void mirrorText(const KernelCodeEdit& source);

    /**
     * @brief Shows source's error mark when source diagnosed exactly the text this editor holds;
     * does nothing otherwise. A diagnosis this editor has pending or running goes on.
     **/
    void copyDiagnosis(const KernelCodeEdit& source);

    /**
     * @brief Makes each editor show the mark the other one diagnoses, for two editors of one knob.
     * The marks only ever flow from the editor that diagnosed to the other.
     **/
    static void shareDiagnoses(KernelCodeEdit& first,
                               KernelCodeEdit& second);

    /**
     * @brief Diagnoses with diagnoser, held weakly, instead of the knob's node.
     **/
    void setDiagnoser(const std::shared_ptr<const KernelSourceDiagnoser>& diagnoser);

    /**
     * @brief Raises editingFinished() now when the user changed the text since the last commit.
     **/
    void commitNow()
    {
        commitIfChanged();
    }

    /**
     * @brief Puts a button in the editor's top-right corner that raises expandRequested().
     **/
    void addExpandButton();

    /**
     * @brief Names the find bar that belongs to this editor: focus moving into it does not commit.
     **/
    void setFindBar(QWidget* bar);

    /**
     * @brief The height in pixels the user dragged the editor to, or 0 while it sizes itself to its
     * code. Setting it overrides the automatic height; 0 gives the automatic height back.
     **/
    int explicitHeight() const
    {
        return _explicitHeight;
    }

    void setExplicitHeight(int height);

    /**
     * @brief Sizes the editor to height as setExplicitHeight() does without raising
     * explicitHeightChanged(), for the steps of a drag; setExplicitHeight() reports the end.
     **/
    void previewExplicitHeight(int height);

    /**
     * @brief The height the editor takes without an explicit one: its line count held between the
     * minimum and the maximum, with the frame, margins and a horizontal scroll bar included.
     **/
    int autoHeight() const;

    /**
     * @brief Makes the editor take whatever height its layout gives it instead of sizing itself to
     * its code or to an explicit height, for an editor that fills a window.
     **/
    void setFillsHeight(bool fills);

    static int minimumAutoLines();
    static int maximumAutoLines();

    /**
     * @brief The font size every kernel editor shares, in points; 0 while none was chosen and the
     * script editor's size applies. Setting it stores it in the user settings and updates the
     * editors that exist.
     **/
    static int sharedFontSize();
    static void setSharedFontSize(int size);

    /**
     * @brief The document positions of the bracket at the cursor and of its partner, or -1 for both
     * when the cursor is not next to a bracket that has one. Brackets inside strings and comments
     * are ignored.
     **/
    QPair<int, int> matchedBrackets() const
    {
        return QPair<int, int>(_matchedBracket, _matchedPartner);
    }

    /**
     * @brief The text of the current error mark, or empty while the code is clean.
     **/
    const QString& diagnosticMessage() const
    {
        return _diagnosticMessage;
    }

    /**
     * @brief Sets the text the editor marks as matches; an empty pattern marks nothing. The marks
     * are drawn together with the current-line, bracket and error marks.
     **/
    void setFindPattern(const QString& pattern,
                        bool caseSensitive);

    int findMatchCount() const
    {
        return _findMatches.size();
    }

    /**
     * @brief The 1-based number of the match the selection covers, or 0 when it covers none.
     **/
    int findCurrentIndex() const;

    /**
     * @brief Selects the next (or previous) match after (before) the selection, wrapping around.
     * Returns false when there is no match.
     **/
    bool findNext(bool forward);

    /**
     * @brief Replaces the selected match when there is one, then selects the next. Returns whether
     * a match was replaced.
     **/
    bool replaceCurrent(const QString& replacement);

    /**
     * @brief Replaces every match as one undoable edit and returns how many there were.
     **/
    int replaceAll(const QString& replacement);

    /**
     * @brief Tells the editor whether a find bar is open, which makes Esc close it.
     **/
    void setFindBarShown(bool shown)
    {
        _findBarShown = shown;
    }

    /**
     * @brief 1 when e asks for the next find match (F3, Ctrl+G), -1 for the previous one (Shift+F3,
     * Shift+Ctrl+G), 0 otherwise.
     **/
    static int findStepOfKey(const QKeyEvent* e);

Q_SIGNALS:

    void editingFinished();

    /**
     * @brief Raised on Ctrl+F (false) and Ctrl+H (true).
     **/
    void findRequested(bool withReplace);

    void findCloseRequested();

    /**
     * @brief Raised on the find-next (true) and find-previous (false) keys.
     **/
    void findStepRequested(bool forward);

    /**
     * @brief Raised when the matches or the selection changed.
     **/
    void findStateChanged();

    /**
     * @brief Raised when the user, not setCodeText(), changed the text.
     **/
    void userTextChanged();

    void expandRequested();

    /**
     * @brief Raised when the status of the editor's mark changes. The status is
     * "Line L, column C: message", or empty when the code is clean.
     **/
    void diagnosticStatusChanged(const QString& status);

    /**
     * @brief Raised when the editor's own diagnosis of its current text lands, never for a mark
     * copied from another editor.
     **/
    void diagnosisComputed();

    void explicitHeightChanged(int height);

    void focusEntered();

protected:
    virtual bool event(QEvent* e) OVERRIDE FINAL;
    virtual bool eventFilter(QObject* watched, QEvent* e) OVERRIDE FINAL;
    virtual void changeEvent(QEvent* e) OVERRIDE FINAL;
    virtual void resizeEvent(QResizeEvent* e) OVERRIDE FINAL;
    virtual void wheelEvent(QWheelEvent* e) OVERRIDE FINAL;
    virtual bool viewportEvent(QEvent* e) OVERRIDE FINAL;
    virtual void paintLineNumberDecoration(QPainter& painter,
                                           const QTextBlock& block,
                                           int top,
                                           int height,
                                           int areaWidth) OVERRIDE FINAL;

private:
    void updateHeight();
    void positionExpandButton();
    void applyEditorFont();
    void commitIfChanged();
    bool autoIndentOnReturn();
    bool indentOnTab(bool unindent);
    bool autoCloseOnKey(const QString& typed);
    bool deleteEmptyPair();
    void toggleLineComment();
    void zoomFont(int step);
    void updateBracketMatch();
    void runDiagnosis();
    void applyDiagnosis(bool hasError, int line, int column, const QString& message);
    void startDiagnosisTimer();
    void clearDiagnosis();
    void recomputeFindMatches();
    bool isFindKey(const QKeyEvent* e) const;

    virtual void keyPressEvent(QKeyEvent* e) OVERRIDE FINAL;
    virtual void keyReleaseEvent(QKeyEvent* e) OVERRIDE FINAL;
    virtual void focusInEvent(QFocusEvent* e) OVERRIDE FINAL;
    virtual void focusOutEvent(QFocusEvent* e) OVERRIDE FINAL;
    virtual void enterEvent(QEnterEvent* e) OVERRIDE FINAL;
    virtual void leaveEvent(QEvent* e) OVERRIDE FINAL;
    virtual void mousePressEvent(QMouseEvent* e) OVERRIDE FINAL;
    virtual void mouseMoveEvent(QMouseEvent* e) OVERRIDE FINAL;
    virtual void mouseReleaseEvent(QMouseEvent* e) OVERRIDE FINAL;
    virtual void dragEnterEvent(QDragEnterEvent* e) OVERRIDE FINAL;
    virtual void dragMoveEvent(QDragMoveEvent* e) OVERRIDE FINAL;
    virtual void dropEvent(QDropEvent* e) OVERRIDE FINAL;
    virtual void hideEvent(QHideEvent* e) OVERRIDE FINAL;

    void handleEditorKey(QKeyEvent* e);
    bool handleCompletionKey(QKeyEvent* e);
    void updateCompletionAfterKey(const QKeyEvent* e,
                                  bool wasShown);
    void requestCompletion(bool explicitRequest);
    void refreshCompletionSources();
    void acceptCompletion();
    void hideCompletion();
    void placeCompletionPopup();

    enum SignatureTrigger {
        // A ( was just typed or inserted: opens only for a known function called right there.
        eSignatureTypedParen,
        // Ctrl+Shift+Space: opens for the nearest enclosing known call.
        eSignatureExplicit,
        // The cursor or the text moved: updates an open popup, closing it once the cursor is out of
        // the call it follows.
        eSignatureFollow
    };

    bool handleSignatureKey(QKeyEvent* e);
    void refreshSignatureHelp(SignatureTrigger trigger);
    void hideSignatureHelp();
    void placeSignaturePopup();
    void followCompletionAnchor();
    void followSignatureAnchor();
    void watchPopupAncestors();
    void releasePopupAncestors();
    QString hoverDocumentation(const QPoint& pos,
                               QRect* wordRect);

private:
    int _animation;
    bool _readOnlyNatron;
    bool _dirty;
    bool _hasChanged;
    bool _settingText;
    bool _mirroring;
    int _explicitHeight;
    int _notifiedHeight;
    bool _fillsHeight;
    QToolButton* _expandButton;
    int _matchedBracket;
    int _matchedPartner;
    KnobWidgetDnDPtr _dnd;
    std::weak_ptr<const KernelSourceDiagnoser> _diagnoser;
    QTimer* _diagnosisTimer;
    quint64 _diagnosisGeneration;
    // The text the current mark describes, valid while _hasDiagnosedText.
    QString _diagnosedText;
    bool _hasDiagnosedText;
    QTextCursor _errorRange;
    int _diagnosticLine;
    int _diagnosticColumn;
    QString _diagnosticMessage;
    QString _diagnosticStatus;
    QString _findPattern;
    bool _findCaseSensitive;
    bool _findBarShown;
    QVector<int> _findMatches;
    std::string _kernelContext;
    QTreeWidget* _completionPopup;
    std::unique_ptr<KernelCompletionSources> _completionSources;
    bool _completionExplicit;
    // Document positions of the text an accepted candidate replaces.
    int _completionBegin;
    int _completionEnd;
    KernelSignaturePopup* _signaturePopup;
    // Hidden while the cursor is inside an unknown call nested in the one anchored, and still
    // following the cursor so it reappears once that call closes.
    bool _signatureSuspended;
    // Sits on the opening parenthesis of the call the signature popup shows, following edits.
    QTextCursor _signatureAnchor;
    // Set while a key is handled, so the cursor moves it makes leave signature help to the one
    // refresh after the key.
    bool _handlingKey;
    KernelSyntaxHighlighter* _highlighter;
    // The editor's ancestors up to its window, watched while a popup shows: the popups are their
    // own windows and must follow when the panel around the editor scrolls.
    QList<QPointer<QWidget>> _watchedAncestors;
    QPointer<QWidget> _findBar;
};

/**
 * @brief The strip under a KernelCodeEdit that drags its height. A double-click gives the
 * automatic height back. The editorHeight property reads and sets the editor's current height, so
 * a script can resize without a pixel-exact drag.
 **/
class KernelCodeResizeHandle
    : public QFrame {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON
    Q_PROPERTY(int editorHeight READ editorHeight WRITE setEditorHeight)

public:
    KernelCodeResizeHandle(KernelCodeEdit* editor,
                           QWidget* parent = 0);

    virtual ~KernelCodeResizeHandle();

    int editorHeight() const;

    void setEditorHeight(int height);

    virtual QSize sizeHint() const OVERRIDE FINAL;

private:
    virtual void paintEvent(QPaintEvent* e) OVERRIDE FINAL;
    virtual void mousePressEvent(QMouseEvent* e) OVERRIDE FINAL;
    virtual void mouseMoveEvent(QMouseEvent* e) OVERRIDE FINAL;
    virtual void mouseReleaseEvent(QMouseEvent* e) OVERRIDE FINAL;
    virtual void mouseDoubleClickEvent(QMouseEvent* e) OVERRIDE FINAL;
    virtual void enterEvent(QEnterEvent* e) OVERRIDE FINAL;
    virtual void leaveEvent(QEvent* e) OVERRIDE FINAL;

private:
    KernelCodeEdit* _editor;
    bool _dragging;
    int _pressGlobalY;
    int _pressHeight;
};

/**
 * @brief The one-line error row under a KernelCodeEdit. It keeps its height whether or not there is
 * an error, so the editor never moves when one appears, and draws a long or multi-line status
 * elided on one line with the whole text in its tool tip. text() holds the whole status.
 **/
class KernelCodeStatusLine
    : public QLabel {
public:
    KernelCodeStatusLine(KernelCodeEdit* editor,
                         QWidget* parent = 0);

    virtual ~KernelCodeStatusLine();

    void setStatus(const QString& status);

    virtual QSize sizeHint() const OVERRIDE FINAL;
    virtual QSize minimumSizeHint() const OVERRIDE FINAL;

private:
    virtual void paintEvent(QPaintEvent* e) OVERRIDE FINAL;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_KernelCodeEdit_h
