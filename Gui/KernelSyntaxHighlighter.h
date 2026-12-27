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

#ifndef Gui_KernelSyntaxHighlighter_h
#define Gui_KernelSyntaxHighlighter_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QSet>
#include <QString>
#include <QSyntaxHighlighter>
#include <QTextBlock>
#include <QTextCharFormat>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Gui/GuiFwd.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief The format of each class of token the kernel highlighter tells apart.
 **/
struct KernelHighlightFormats {
    QTextCharFormat keyword;
    QTextCharFormat type;
    QTextCharFormat function;
    QTextCharFormat variable;
    QTextCharFormat attribute;
    QTextCharFormat number;
    QTextCharFormat string;
    QTextCharFormat comment;

    /// The script editor's colours from the settings, so a theme applies to both editors.
    static KernelHighlightFormats fromSettings();
};

/**
 * @brief Highlights kernel source one block at a time. A block's state says whether it ends inside a
 * block comment, so an edit re-lexes only the lines it touches and what follows until the state
 * settles. The token rules follow KernelLexer; identifiers are classified by the catalogue for the
 * context the code runs in.
 **/
class KernelSyntaxHighlighter
    : public QSyntaxHighlighter {
public:
    /// contextId is a catalogue context id or alias; an unknown one leaves only keywords and types.
    KernelSyntaxHighlighter(QTextDocument* document,
                            const std::string& contextId,
                            const KernelHighlightFormats& formats);

    /// Reads the formats from the settings, for the editors that are not under test.
    KernelSyntaxHighlighter(QTextDocument* document,
                            const std::string& contextId);

    virtual ~KernelSyntaxHighlighter();

    void setFormats(const KernelHighlightFormats& formats);

    /// The names valid as bare variables. Built-ins are not among them: they exist only as @name.
    void setVariables(const QSet<QString>& names);

    static bool endsInComment(const QTextBlock& block);

protected:
    virtual void highlightBlock(const QString& text) OVERRIDE FINAL;

private:
    void loadWords(const std::string& contextId);

    KernelHighlightFormats _formats;
    QSet<QString> _keywords;
    QSet<QString> _types;
    QSet<QString> _functions;
    QSet<QString> _variables;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_KernelSyntaxHighlighter_h
