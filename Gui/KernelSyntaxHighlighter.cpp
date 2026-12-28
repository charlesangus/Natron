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

#include "KernelSyntaxHighlighter.h"

#include <QColor>
#include <QFont>

#include "Engine/Kernel/KernelCatalogue.h"
#include "Engine/Kernel/KernelParser.h"
#include "Engine/Settings.h"

#include "Gui/GuiApplicationManager.h"

NATRON_NAMESPACE_ENTER

namespace {

enum BlockState {
    eStateNormal = 0,
    eStateInComment = 1,
};

bool
isIdentStart(QChar c)
{
    return c.unicode() < 128 && (c.isLetter() || c == QLatin1Char('_'));
}

bool
isIdentChar(QChar c)
{
    return c.unicode() < 128 && (c.isLetterOrNumber() || c == QLatin1Char('_'));
}

bool
isDigit(QChar c)
{
    return c >= QLatin1Char('0') && c <= QLatin1Char('9');
}

QChar
charAt(const QString& s,
       int i)
{
    return i >= 0 && i < s.size() ? s.at(i) : QChar();
}

// Same rule as KernelLexer::prefixLength: a type letter, optionally followed by "[]", right before '@'.
int
prefixLength(const QString& s,
             int i)
{
    static const QString letters = QStringLiteral("fivpsu234d");
    if (!letters.contains(s.at(i))) {
        return 0;
    }
    if (i > 0 && isIdentChar(s.at(i - 1))) {
        return 0;
    }
    if (charAt(s, i + 1) == QLatin1Char('@')) {
        return 1;
    }
    if (charAt(s, i + 1) == QLatin1Char('[') && charAt(s, i + 2) == QLatin1Char(']') && charAt(s, i + 3) == QLatin1Char('@')) {
        return 3;
    }

    return 0;
}

// The end of a number literal starting at i, scanned like KernelLexer::number.
int
numberEnd(const QString& s,
          int i)
{
    if (s.at(i) == QLatin1Char('0') && (charAt(s, i + 1) == QLatin1Char('x') || charAt(s, i + 1) == QLatin1Char('X'))) {
        i += 2;
        while (i < s.size() && (isDigit(s.at(i)) || (s.at(i).toLower() >= QLatin1Char('a') && s.at(i).toLower() <= QLatin1Char('f')))) {
            ++i;
        }

        return i;
    }
    while (i < s.size() && isDigit(s.at(i))) {
        ++i;
    }
    if (charAt(s, i) == QLatin1Char('.')) {
        ++i;
        while (i < s.size() && isDigit(s.at(i))) {
            ++i;
        }
    }
    if (charAt(s, i) == QLatin1Char('e') || charAt(s, i) == QLatin1Char('E')) {
        int k = i + 1;
        if (charAt(s, k) == QLatin1Char('+') || charAt(s, k) == QLatin1Char('-')) {
            ++k;
        }
        if (isDigit(charAt(s, k))) {
            i = k;
            while (i < s.size() && isDigit(s.at(i))) {
                ++i;
            }
        }
    }
    if (charAt(s, i) == QLatin1Char('f') || charAt(s, i) == QLatin1Char('F')) {
        ++i;
    }

    return i;
}

QTextCharFormat
makeFormat(double r,
           double g,
           double b,
           bool bold = false,
           bool italic = false)
{
    QTextCharFormat format;

    format.setForeground(QColor::fromRgbF(qBound(0., r, 1.), qBound(0., g, 1.), qBound(0., b, 1.)));
    if (bold) {
        format.setFontWeight(QFont::Bold);
    }
    if (italic) {
        format.setFontItalic(true);
    }

    return format;
}

void
addWords(QSet<QString>& set,
         const std::vector<std::string>& words)
{
    for (const std::string& w : words) {
        set.insert(QString::fromStdString(w));
    }
}

} // namespace

KernelHighlightFormats
KernelHighlightFormats::fromSettings()
{
    const SettingsPtr s = appPTR->getCurrentSettings();
    KernelHighlightFormats f;
    double r, g, b;

    s->getSEKeywordColor(&r, &g, &b);
    f.keyword = makeFormat(r, g, b, true);
    s->getSEDefClassColor(&r, &g, &b);
    f.type = makeFormat(r, g, b);
    s->getSESelfColor(&r, &g, &b);
    f.function = makeFormat(r, g, b, true);
    f.variable = makeFormat(r, g, b, false, true);
    s->getSENumbersColor(&r, &g, &b);
    f.number = makeFormat(r, g, b);
    f.attribute = makeFormat(r, g, b, true);
    s->getSEStringsColor(&r, &g, &b);
    f.string = makeFormat(r, g, b);
    s->getSECommentsColor(&r, &g, &b);
    f.comment = makeFormat(r, g, b, false, true);

    return f;
}

KernelSyntaxHighlighter::KernelSyntaxHighlighter(QTextDocument* document,
                                                 const std::string& contextId,
                                                 const KernelHighlightFormats& formats)
    : QSyntaxHighlighter(document)
    , _formats(formats)
{
    loadWords(contextId);
}

KernelSyntaxHighlighter::KernelSyntaxHighlighter(QTextDocument* document,
                                                 const std::string& contextId)
    : KernelSyntaxHighlighter(document, contextId, KernelHighlightFormats::fromSettings())
{
}

KernelSyntaxHighlighter::~KernelSyntaxHighlighter()
{
}

void
KernelSyntaxHighlighter::setFormats(const KernelHighlightFormats& formats)
{
    _formats = formats;
    rehighlight();
}

void
KernelSyntaxHighlighter::loadWords(const std::string& contextId)
{
    addWords(_keywords, kernelReservedKeywords());
    addWords(_types, kernelTypeKeywords());

    const KernelCatalogue& catalogue = KernelCatalogue::instance();
    const KernelCatalogueContext* context = catalogue.context(contextId);
    if (!context) {
        return;
    }
    for (const KernelCatalogueFunction* function : catalogue.functionsFor(context->id)) {
        _functions.insert(QString::fromStdString(function->name));
    }
}

void
KernelSyntaxHighlighter::setVariables(const QSet<QString>& names)
{
    if (names == _variables) {
        return;
    }
    _variables = names;
    rehighlight();
}

bool
KernelSyntaxHighlighter::endsInComment(const QTextBlock& block)
{
    return block.isValid() && block.userState() == eStateInComment;
}

void
KernelSyntaxHighlighter::highlightBlock(const QString& text)
{
    const int size = text.size();
    int i = 0;
    int state = eStateNormal;

    if (previousBlockState() == eStateInComment) {
        const int end = text.indexOf(QLatin1String("*/"));
        if (end < 0) {
            setFormat(0, size, _formats.comment);
            setCurrentBlockState(eStateInComment);

            return;
        }
        i = end + 2;
        setFormat(0, i, _formats.comment);
    }

    while (i < size) {
        const QChar c = text.at(i);
        if (c.isSpace()) {
            ++i;
        } else if (c == QLatin1Char('/') && charAt(text, i + 1) == QLatin1Char('/')) {
            setFormat(i, size - i, _formats.comment);
            i = size;
        } else if (c == QLatin1Char('/') && charAt(text, i + 1) == QLatin1Char('*')) {
            const int end = text.indexOf(QLatin1String("*/"), i + 2);
            if (end < 0) {
                setFormat(i, size - i, _formats.comment);
                state = eStateInComment;
                i = size;
            } else {
                setFormat(i, end + 2 - i, _formats.comment);
                i = end + 2;
            }
        } else if (c == QLatin1Char('"') || c == QLatin1Char('\'')) {
            const int start = i++;
            while (i < size && text.at(i) != c) {
                i += text.at(i) == QLatin1Char('\\') ? 2 : 1;
            }
            i = qMin(i + 1, size);
            setFormat(start, i - start, _formats.string);
        } else if (c == QLatin1Char('@') || prefixLength(text, i) > 0) {
            const int start = i;
            i += prefixLength(text, i) + 1;
            const int nameStart = i;
            while (i < size && isIdentChar(text.at(i))) {
                ++i;
            }
            if (i > nameStart) {
                setFormat(start, i - start, _formats.attribute);
            }
        } else if (isIdentStart(c)) {
            const int start = i;
            while (i < size && isIdentChar(text.at(i))) {
                ++i;
            }
            const QString word = text.mid(start, i - start);
            if (_keywords.contains(word)) {
                setFormat(start, i - start, _formats.keyword);
            } else if (_types.contains(word)) {
                setFormat(start, i - start, _formats.type);
            } else if (_variables.contains(word)) {
                setFormat(start, i - start, _formats.variable);
            } else if (_functions.contains(word)) {
                setFormat(start, i - start, _formats.function);
            }
        } else if (isDigit(c) || (c == QLatin1Char('.') && isDigit(charAt(text, i + 1)))) {
            const int start = i;
            i = numberEnd(text, i);
            setFormat(start, i - start, _formats.number);
        } else {
            ++i;
        }
    }
    setCurrentBlockState(state);
}

NATRON_NAMESPACE_EXIT
