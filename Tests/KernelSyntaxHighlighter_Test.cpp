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

#include "Global/Macros.h"

#include <QtCore/QString>
#include <QtGui/QColor>
#include <QtGui/QTextBlock>
#include <QtGui/QTextCharFormat>
#include <QtGui/QTextDocument>
#include <QtGui/QTextLayout>

#include <gtest/gtest.h>

#include "Gui/KernelSyntaxHighlighter.h"

NATRON_NAMESPACE_USING

namespace {

QTextCharFormat
colourFormat(int red)
{
    QTextCharFormat format;

    format.setForeground(QColor(red, 0, 0));

    return format;
}

const int kKeyword = 10;
const int kType = 20;
const int kFunction = 30;
const int kVariable = 40;
const int kAttribute = 50;
const int kNumber = 60;
const int kString = 70;
const int kComment = 80;
const int kPlain = -1;

KernelHighlightFormats
testFormats()
{
    KernelHighlightFormats f;

    f.keyword = colourFormat(kKeyword);
    f.type = colourFormat(kType);
    f.function = colourFormat(kFunction);
    f.variable = colourFormat(kVariable);
    f.attribute = colourFormat(kAttribute);
    f.number = colourFormat(kNumber);
    f.string = colourFormat(kString);
    f.comment = colourFormat(kComment);

    return f;
}

// The red component of the format at a column of a line, or kPlain where nothing is formatted.
int
formatAt(const QTextDocument& document,
         int line,
         int column)
{
    const QTextBlock block = document.findBlockByNumber(line);
    const QVector<QTextLayout::FormatRange> ranges = block.layout()->formats();

    for (const QTextLayout::FormatRange& range : ranges) {
        if (column >= range.start && column < range.start + range.length) {
            return range.format.foreground().color().red();
        }
    }

    return kPlain;
}

struct Highlighted {
    QTextDocument document;
    KernelSyntaxHighlighter highlighter;

    explicit Highlighted(const char* source,
                         const char* context = "geometry")
        : document()
        , highlighter(&document, context, testFormats())
    {
        document.setPlainText(QString::fromUtf8(source));
        highlighter.rehighlight();
    }
};

} // namespace

TEST(KernelSyntaxHighlighter, ClassifiesEachTokenClass)
{
    Highlighted h("float x = noise(@ptnum) + ptnum * 1.5e2; return;");

    EXPECT_EQ(kType, formatAt(h.document, 0, 0));
    EXPECT_EQ(kType, formatAt(h.document, 0, 4));
    EXPECT_EQ(kPlain, formatAt(h.document, 0, 5));
    EXPECT_EQ(kPlain, formatAt(h.document, 0, 6));
    EXPECT_EQ(kFunction, formatAt(h.document, 0, 10));
    EXPECT_EQ(kFunction, formatAt(h.document, 0, 14));
    EXPECT_EQ(kAttribute, formatAt(h.document, 0, 16));
    EXPECT_EQ(kAttribute, formatAt(h.document, 0, 21));
    EXPECT_EQ(kPlain, formatAt(h.document, 0, 22));
    EXPECT_EQ(kPlain, formatAt(h.document, 0, 27));
    EXPECT_EQ(kNumber, formatAt(h.document, 0, 36));
    EXPECT_EQ(kNumber, formatAt(h.document, 0, 38));
    EXPECT_EQ(kKeyword, formatAt(h.document, 0, 44));
}

TEST(KernelSyntaxHighlighter, StringsEndAtTheClosingQuoteAndSkipEscapes)
{
    Highlighted h("s = \"a\\\"b\" + 1; // t");

    EXPECT_EQ(kPlain, formatAt(h.document, 0, 3));
    EXPECT_EQ(kString, formatAt(h.document, 0, 4));
    EXPECT_EQ(kString, formatAt(h.document, 0, 7));
    EXPECT_EQ(kString, formatAt(h.document, 0, 9));
    EXPECT_EQ(kPlain, formatAt(h.document, 0, 10));
    EXPECT_EQ(kNumber, formatAt(h.document, 0, 13));
    EXPECT_EQ(kComment, formatAt(h.document, 0, 16));
    EXPECT_EQ(kComment, formatAt(h.document, 0, 19));
}

TEST(KernelSyntaxHighlighter, AttributesKeepTheirPrefixAndBrackets)
{
    Highlighted h("v@Cd[]; i[]@ids; @P; f@x[0];");

    EXPECT_EQ(kAttribute, formatAt(h.document, 0, 0));
    EXPECT_EQ(kAttribute, formatAt(h.document, 0, 1));
    EXPECT_EQ(kAttribute, formatAt(h.document, 0, 3));
    EXPECT_EQ(kPlain, formatAt(h.document, 0, 4));
    EXPECT_EQ(kPlain, formatAt(h.document, 0, 5));
    EXPECT_EQ(kAttribute, formatAt(h.document, 0, 8));
    EXPECT_EQ(kAttribute, formatAt(h.document, 0, 10));
    EXPECT_EQ(kAttribute, formatAt(h.document, 0, 14));
    EXPECT_EQ(kPlain, formatAt(h.document, 0, 15));
    EXPECT_EQ(kAttribute, formatAt(h.document, 0, 17));
    EXPECT_EQ(kAttribute, formatAt(h.document, 0, 18));
    EXPECT_EQ(kAttribute, formatAt(h.document, 0, 22));
    EXPECT_EQ(kAttribute, formatAt(h.document, 0, 23));
    EXPECT_EQ(kPlain, formatAt(h.document, 0, 24));
    EXPECT_EQ(kNumber, formatAt(h.document, 0, 25));
}

TEST(KernelSyntaxHighlighter, ABlockCommentSpansLines)
{
    Highlighted h("x = 1; /* first\nstill comment 2\nlast */ y = 3;\nfloat z; /* a */ 4");

    EXPECT_EQ(kNumber, formatAt(h.document, 0, 4));
    EXPECT_EQ(kComment, formatAt(h.document, 0, 7));
    EXPECT_EQ(kComment, formatAt(h.document, 0, 14));
    EXPECT_EQ(kComment, formatAt(h.document, 1, 0));
    EXPECT_EQ(kComment, formatAt(h.document, 1, 14));
    EXPECT_EQ(kComment, formatAt(h.document, 2, 0));
    EXPECT_EQ(kComment, formatAt(h.document, 2, 6));
    EXPECT_EQ(kPlain, formatAt(h.document, 2, 7));
    EXPECT_EQ(kPlain, formatAt(h.document, 2, 8));
    EXPECT_EQ(kNumber, formatAt(h.document, 2, 12));
    EXPECT_EQ(kType, formatAt(h.document, 3, 0));
    EXPECT_EQ(kComment, formatAt(h.document, 3, 9));
    EXPECT_EQ(kNumber, formatAt(h.document, 3, 17));
}

TEST(KernelSyntaxHighlighter, EditingAnOpeningCommentRehighlightsTheLinesAfterIt)
{
    Highlighted h("a = 1;\nb = 2;\nc = 3;");

    EXPECT_EQ(kNumber, formatAt(h.document, 2, 4));

    QTextCursor cursor(&h.document);
    cursor.insertText(QString::fromUtf8("/*"));
    h.highlighter.rehighlight();
    EXPECT_EQ(kComment, formatAt(h.document, 2, 4));

    cursor.setPosition(0);
    cursor.deleteChar();
    cursor.deleteChar();
    h.highlighter.rehighlight();
    EXPECT_EQ(kNumber, formatAt(h.document, 2, 4));
}

TEST(KernelSyntaxHighlighter, OnlyDeclaredNamesAreVariables)
{
    Highlighted h("ptnum Frame amount noise");

    EXPECT_EQ(kPlain, formatAt(h.document, 0, 0));
    EXPECT_EQ(kPlain, formatAt(h.document, 0, 6));
    EXPECT_EQ(kPlain, formatAt(h.document, 0, 12));

    QSet<QString> names;
    names.insert(QString::fromUtf8("amount"));
    h.highlighter.setVariables(names);
    EXPECT_EQ(kPlain, formatAt(h.document, 0, 0));
    EXPECT_EQ(kVariable, formatAt(h.document, 0, 12));
    EXPECT_EQ(kFunction, formatAt(h.document, 0, 19));

    h.highlighter.setVariables(QSet<QString>());
    EXPECT_EQ(kPlain, formatAt(h.document, 0, 12));
}

TEST(KernelSyntaxHighlighter, WordsBelongToTheContext)
{
    Highlighted unknown("noise float", "no-such-context");

    EXPECT_EQ(kPlain, formatAt(unknown.document, 0, 0));
    EXPECT_EQ(kType, formatAt(unknown.document, 0, 6));
}
