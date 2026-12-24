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

#ifndef SCRIPTTEXTEDIT_H
#define SCRIPTTEXTEDIT_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QPainter>
#include <QPlainTextEdit>
#include <QRegularExpression>
#include <QSize>
#include <QSyntaxHighlighter>
#include <QTextBlock>
#include <QTextEdit>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Global/QtCompat.h"

#include "Gui/GuiFwd.h"

NATRON_NAMESPACE_ENTER

struct PySyntaxHighlighterPrivate;

class PySyntaxHighlighter
    : public QSyntaxHighlighter
{
public:

    PySyntaxHighlighter(QTextDocument *parent = 0);

    virtual ~PySyntaxHighlighter();

    void reload();

private:

    virtual void highlightBlock(const QString &text) OVERRIDE FINAL;
    bool matchMultiline(const QString &text, const QRegularExpression &delimiter, const int inState, const QTextCharFormat &style);

    std::unique_ptr<PySyntaxHighlighterPrivate> _imp;
};

class LineNumberWidget;

/**
 * @brief A plain text edit with a line-number gutter and a highlighted current line.
 **/
class LineNumberedPlainTextEdit
    : public QPlainTextEdit {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
GCC_DIAG_SUGGEST_OVERRIDE_ON

    friend class LineNumberWidget;

public:
    explicit LineNumberedPlainTextEdit(QWidget* parent);

    virtual ~LineNumberedPlainTextEdit();

    int getLineNumberAreaWidth();

protected:
    virtual void resizeEvent(QResizeEvent* event) OVERRIDE;

    /**
     * @brief Called for every visible line while the gutter paints, after the fill and before the
     * number. Draws nothing by default.
     **/
    virtual void paintLineNumberDecoration(QPainter& painter,
                                           const QTextBlock& block,
                                           int top,
                                           int height,
                                           int areaWidth);

    void updateLineNumberGutter();

protected Q_SLOTS:

    void highlightCurrentLine();

private Q_SLOTS:

    void updateLineNumberAreaWidth(int newBlockCount);
    void updateLineNumberArea(const QRect &, int);

private:

    void lineNumberAreaPaintEvent(QPaintEvent *event);

    LineNumberWidget* _lineNumber;
};

class InputScriptTextEdit
    : public LineNumberedPlainTextEdit {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    InputScriptTextEdit(Gui* gui,
                        QWidget* parent);

    virtual ~InputScriptTextEdit();

    void reloadHighlighter();

private:
    virtual void dragEnterEvent(QDragEnterEvent* e) OVERRIDE FINAL;
    virtual void dropEvent(QDropEvent* e) OVERRIDE FINAL;
    virtual void dragMoveEvent(QDragMoveEvent* e) OVERRIDE FINAL;
    virtual void enterEvent(QEnterEvent* e) OVERRIDE FINAL;
    virtual void leaveEvent(QEvent* e) OVERRIDE FINAL;

private:
    PySyntaxHighlighter* _highlighter;
    Gui* _gui;
};

class LineNumberWidget
    : public QWidget
{
public:
    LineNumberWidget(LineNumberedPlainTextEdit* editor)
        : QWidget(editor)
        , codeEditor(editor)
    {
        codeEditor = editor;
    }

    virtual QSize sizeHint() const OVERRIDE FINAL
    {
        return QSize(codeEditor->getLineNumberAreaWidth(), 0);
    }

protected:

    virtual void paintEvent(QPaintEvent *event) OVERRIDE FINAL
    {
        codeEditor->lineNumberAreaPaintEvent(event);
    }

private:
    LineNumberedPlainTextEdit* codeEditor;
};

class OutputScriptTextEdit
    : public QTextEdit
{
GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
GCC_DIAG_SUGGEST_OVERRIDE_ON

public:

    OutputScriptTextEdit(QWidget* parent);

    virtual ~OutputScriptTextEdit();

Q_SIGNALS:

    void userScrollChanged(bool atBottom);

private:

    virtual void showEvent(QShowEvent* e) OVERRIDE FINAL;
    virtual void scrollContentsBy(int dx, int dy) OVERRIDE FINAL;
};

NATRON_NAMESPACE_EXIT

#endif // SCRIPTTEXTEDIT_H
