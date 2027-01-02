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

#include <algorithm>
#include <cmath>

#include <QByteArray>
#include <QColor>
#include <QDir>
#include <QFile>
#include <QIcon>
#include <QImage>
#include <QPainter>
#include <QPixmap>
#include <QPixmapCache>
#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <QStyleOptionGraphicsItem>
#include <QTemporaryDir>

#include <gtest/gtest.h>

#include "Gui/NodeGraphTextItem.h"
#include "Gui/ThemedIcon.h"

NATRON_NAMESPACE_USING

namespace {

// A glyph in the same shape the vendored Lucide/natron files use: currentColor fill,
// a 2px stroke, on the 24-unit grid. recolor()/renderPixmap() only look at those two
// tokens, so one circle is enough to exercise them without vendoring a real file here.
const char* kGlyphSvg = "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"24\" height=\"24\" viewBox=\"0 0 24 24\" "
                        "fill=\"none\" stroke=\"currentColor\" stroke-width=\"2\" stroke-linecap=\"round\" "
                        "stroke-linejoin=\"round\"><circle cx=\"12\" cy=\"12\" r=\"10\"/></svg>";

// renderPixmap() and icon() read the glyph from disk by path, so the fixture writes it to a
// temp file rather than passing bytes directly.
class ThemedIconTest
    : public ::testing::Test {
protected:
    QString glyphPath;

    void SetUp() override
    {
        glyphPath = tmpDir.filePath(QString::fromUtf8("glyph.svg"));
        QFile file(glyphPath);
        ASSERT_TRUE(file.open(QIODevice::WriteOnly));
        file.write(kGlyphSvg);
    }

private:
    QTemporaryDir tmpDir;
};

} // anon namespace

TEST(ThemedIcon, RecolorSubstitutesCurrentColor)
{
    const QByteArray recolored = ThemedIcon::recolor(QByteArray(kGlyphSvg), QColor(255, 0, 0));

    EXPECT_FALSE(recolored.contains("currentColor"));
    EXPECT_TRUE(recolored.contains("#ff0000"));
}

TEST(ThemedIcon, RecolorRewritesStrokeWidth)
{
    const QByteArray recolored = ThemedIcon::recolor(QByteArray(kGlyphSvg), QColor(255, 0, 0));

    EXPECT_FALSE(recolored.contains("stroke-width=\"2\""));
    EXPECT_TRUE(recolored.contains("stroke-width=\"1.5\""));
}

TEST_F(ThemedIconTest, RenderPixmapAtDpr2DoublesDeviceSize)
{
    const QPixmap pix1x = ThemedIcon::renderPixmap(glyphPath, 24, QColor(255, 0, 0), 1.);
    const QPixmap pix2x = ThemedIcon::renderPixmap(glyphPath, 24, QColor(255, 0, 0), 2.);

    EXPECT_EQ(24, pix1x.width());
    EXPECT_EQ(24, pix1x.height());
    EXPECT_EQ(48, pix2x.width());
    EXPECT_EQ(48, pix2x.height());
    EXPECT_DOUBLE_EQ(2., pix2x.devicePixelRatio());
}

TEST_F(ThemedIconTest, IconNormalOnAndOffPixmapsDiffer)
{
    const QIcon icon = ThemedIcon::icon(glyphPath, 24);
    const QImage off = icon.pixmap(24, QIcon::Normal, QIcon::Off).toImage();
    const QImage on = icon.pixmap(24, QIcon::Normal, QIcon::On).toImage();

    ASSERT_FALSE(off.isNull());
    ASSERT_FALSE(on.isNull());
    EXPECT_NE(off, on);
}

namespace {
// The left third is line colour and the right half the first accent, each a solid fill, so a
// pixel in either reads back exactly the colour it was drawn in.
QByteArray
accentGlyphSvg()
{
    return QByteArray("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"24\" height=\"24\" viewBox=\"0 0 24 24\">"
                      "<rect x=\"0\" y=\"0\" width=\"8\" height=\"24\" fill=\"currentColor\"/>"
                      "<rect x=\"12\" y=\"0\" width=\"12\" height=\"24\" fill=\"")
        + ThemedIcon::accentPalette().front().name().toLatin1() + QByteArray("\"/></svg>");
}

const QPoint kLinePixel(3, 12);
const QPoint kAccentPixel(18, 12);

class ThemedIconAccentTest
    : public ::testing::Test {
protected:
    QString glyphPath;

    void SetUp() override
    {
        QPixmapCache::clear();
        glyphPath = tmpDir.filePath(QString::fromUtf8("accent.svg"));
        QFile file(glyphPath);
        ASSERT_TRUE(file.open(QIODevice::WriteOnly));
        file.write(accentGlyphSvg());
    }

    QImage draw(QIcon::Mode mode,
                QIcon::State state) const
    {
        return ThemedIcon::icon(glyphPath, 24).pixmap(QSize(24, 24), 1., mode, state).toImage();
    }

private:
    QTemporaryDir tmpDir;
};
} // anon namespace

TEST(ThemedIcon, AccentPaletteIsSmallOpaqueAndDistinct)
{
    const std::vector<QColor>& palette = ThemedIcon::accentPalette();

    ASSERT_FALSE(palette.empty());
    EXPECT_LE(palette.size(), (size_t)4);
    for (size_t i = 0; i < palette.size(); ++i) {
        EXPECT_EQ(255, palette[i].alpha());
        EXPECT_TRUE(ThemedIcon::isAccentColor(palette[i]));
        for (size_t j = i + 1; j < palette.size(); ++j) {
            EXPECT_NE(palette[i], palette[j]);
        }
    }
    EXPECT_FALSE(ThemedIcon::isAccentColor(QColor(0, 0, 0)));
}

TEST(ThemedIcon, RecolorLeavesAccentsAloneWhenEnabled)
{
    const QByteArray accent = ThemedIcon::accentPalette().front().name().toLatin1();
    const QByteArray recolored = ThemedIcon::recolor(accentGlyphSvg(), QColor(200, 200, 200), 24);

    EXPECT_TRUE(recolored.contains(accent));
    EXPECT_TRUE(recolored.contains("#c8c8c8"));
    EXPECT_FALSE(recolored.contains("currentColor"));
}

TEST(ThemedIcon, RecolorDimsAccentsTowardsTheBase)
{
    const QColor accent = ThemedIcon::accentPalette().front();
    const QColor base(48, 48, 48);
    const QColor expected((int)std::lround(48 * 0.6 + accent.red() * 0.4),
                          (int)std::lround(48 * 0.6 + accent.green() * 0.4),
                          (int)std::lround(48 * 0.6 + accent.blue() * 0.4));

    EXPECT_EQ(expected, ThemedIcon::dimmedAccent(accent, base));

    const QByteArray recolored = ThemedIcon::recolor(accentGlyphSvg(), QColor(200, 200, 200), 24, base);
    EXPECT_FALSE(recolored.contains(accent.name().toLatin1()));
    EXPECT_TRUE(recolored.contains(expected.name().toLatin1()));
    EXPECT_TRUE(recolored.contains("#c8c8c8"));
}

TEST(ThemedIcon, DimmedAccentsGetTheirOwnCacheKey)
{
    const QString path = QString::fromUtf8("glyph.svg");
    const QColor color(200, 200, 200);

    EXPECT_NE(ThemedIcon::pixmapCacheKey(path, 24, color, 1.), ThemedIcon::pixmapCacheKey(path, 24, color, 1., QColor(48, 48, 48)));
}

TEST_F(ThemedIconAccentTest, EnabledIconDrawsAccentsAsTheyAre)
{
    const QImage image = draw(QIcon::Normal, QIcon::Off);

    ASSERT_FALSE(image.isNull());
    EXPECT_EQ(ThemedIcon::themeTextColor().name(), image.pixelColor(kLinePixel).name());
    EXPECT_EQ(ThemedIcon::accentPalette().front().name(), image.pixelColor(kAccentPixel).name());
}

TEST_F(ThemedIconAccentTest, OnIconTakesTheSelectionColourForLinesOnly)
{
    const QImage image = draw(QIcon::Normal, QIcon::On);

    ASSERT_FALSE(image.isNull());
    EXPECT_EQ(ThemedIcon::themeSelectionColor().name(), image.pixelColor(kLinePixel).name());
    EXPECT_EQ(ThemedIcon::accentPalette().front().name(), image.pixelColor(kAccentPixel).name());
}

TEST_F(ThemedIconAccentTest, DisabledIconDimsAccentsWithItsLines)
{
    const QImage image = draw(QIcon::Disabled, QIcon::Off);
    const QColor dimmed = ThemedIcon::dimmedAccent(ThemedIcon::accentPalette().front(), ThemedIcon::themeBaseColor());

    ASSERT_FALSE(image.isNull());
    EXPECT_EQ(ThemedIcon::themeDisabledColor().name(), image.pixelColor(kLinePixel).name());
    EXPECT_EQ(dimmed.name(), image.pixelColor(kAccentPixel).name());
    EXPECT_NE(ThemedIcon::accentPalette().front().name(), dimmed.name());
}

namespace {
// Every colour value an SVG can carry: presentation attributes and style declarations of the
// painting properties. The values that are not colours (none, url(), inherit) are skipped below.
const QRegularExpression kColourProperty(QString::fromUtf8(
    "\\b(fill|stroke|stop-color|flood-color|lighting-color|color)\\s*(?:=\\s*[\"']([^\"']*)[\"']|:\\s*([^;\"'}]*))"));

QStringList
coloursOutsidePalette(const QByteArray& svgData)
{
    QStringList bad;
    QRegularExpressionMatchIterator it = kColourProperty.globalMatch(QString::fromUtf8(svgData));

    while (it.hasNext()) {
        const QRegularExpressionMatch match = it.next();
        const QString value = (match.captured(2).isNull() ? match.captured(3) : match.captured(2)).trimmed();
        if ((value == QString::fromUtf8("currentColor")) || (value == QString::fromUtf8("none")) || (value == QString::fromUtf8("inherit")) || value.startsWith(QString::fromUtf8("url("))) {
            continue;
        }
        // recolor() matches accents by their exact lowercase spelling, so any other spelling of
        // an accent would be drawn undimmed when disabled.
        const QColor parsed = QColor::fromString(value);
        if (!parsed.isValid() || !ThemedIcon::isAccentColor(parsed) || (parsed.name() != value)) {
            bad << (match.captured(1) + QLatin1Char('=') + value);
        }
    }

    return bad;
}

// The node icons that ship: every SVG the native nodes register, and the SVGs the bundled
// PyPlugs name as their icon. An SVG left in PyPlugs that no script uses is not drawn.
QStringList
shippedNodeIconSvgs()
{
    const QString root = QString::fromUtf8(NATRON_TESTS_SOURCE_DIR);
    const QStringList svgFilter(QString::fromUtf8("*.svg"));
    QStringList result;

    const QDir nativeDir(root + QString::fromUtf8("/Gui/Resources/Images/NativeNodes"));
    for (const QString& name : nativeDir.entryList(svgFilter, QDir::Files, QDir::Name)) {
        result << nativeDir.filePath(name);
    }

    const QDir pyPlugsDir(root + QString::fromUtf8("/Gui/Resources/PyPlugs"));
    QByteArray scripts;
    for (const QString& name : pyPlugsDir.entryList(QStringList(QString::fromUtf8("*.py")), QDir::Files)) {
        QFile file(pyPlugsDir.filePath(name));
        if (file.open(QIODevice::ReadOnly)) {
            scripts += file.readAll();
        }
    }
    for (const QString& name : pyPlugsDir.entryList(svgFilter, QDir::Files, QDir::Name)) {
        const QByteArray file = name.toUtf8();
        if (scripts.contains('"' + file + '"') || scripts.contains('\'' + file + '\'')) {
            result << pyPlugsDir.filePath(name);
        }
    }

    return result;
}
} // anon namespace

TEST(ThemedIcon, PaletteCheckFlagsColoursOutsideIt)
{
    const QByteArray accent = ThemedIcon::accentPalette().front().name().toLatin1();

    EXPECT_TRUE(coloursOutsidePalette(accentGlyphSvg()).isEmpty());
    EXPECT_TRUE(coloursOutsidePalette("<path style=\"fill:" + accent + ";stroke:none\" stroke-width=\"2\"/>").isEmpty());
    EXPECT_EQ(1, coloursOutsidePalette("<path fill=\"#123456\"/>").size());
    EXPECT_EQ(1, coloursOutsidePalette("<path style=\"fill:rgb(142,189,141);\"/>").size());
    EXPECT_EQ(1, coloursOutsidePalette("<stop stop-color=\"white\"/>").size());
    EXPECT_EQ(1, coloursOutsidePalette("<path fill=\"" + accent.toUpper() + "\"/>").size());
}

TEST(ThemedIcon, ShippedNodeIconsUseOnlyThePalette)
{
    const QStringList paths = shippedNodeIconSvgs();

    ASSERT_FALSE(paths.isEmpty());
    for (const QString& path : paths) {
        QFile file(path);
        ASSERT_TRUE(file.open(QIODevice::ReadOnly)) << path.toStdString();
        const QStringList bad = coloursOutsidePalette(file.readAll());
        EXPECT_TRUE(bad.isEmpty()) << path.toStdString() << ": " << bad.join(QString::fromUtf8(", ")).toStdString();
    }
}

TEST(ThemedIcon, PixmapCacheKeyIncludesSize)
{
    const QColor color(255, 0, 0);
    const QString key24 = ThemedIcon::pixmapCacheKey(QString::fromUtf8("glyph.svg"), 24, color, 1.);
    const QString key18 = ThemedIcon::pixmapCacheKey(QString::fromUtf8("glyph.svg"), 18, color, 1.);
    const QString key24Again = ThemedIcon::pixmapCacheKey(QString::fromUtf8("glyph.svg"), 24, color, 1.);

    EXPECT_NE(key24, key18);
    EXPECT_EQ(key24, key24Again);
}

TEST(ThemedIcon, StrokeKeepsItsScreenWeightBelow18Px)
{
    EXPECT_DOUBLE_EQ(ThemedIcon::STROKE_WIDTH, ThemedIcon::strokeWidthFor(24));
    EXPECT_DOUBLE_EQ(ThemedIcon::STROKE_WIDTH, ThemedIcon::strokeWidthFor(18));
    EXPECT_DOUBLE_EQ(ThemedIcon::STROKE_WIDTH * 18. / 12., ThemedIcon::strokeWidthFor(12));
    EXPECT_DOUBLE_EQ(2.5, ThemedIcon::strokeWidthFor(4));

    const QByteArray recolored = ThemedIcon::recolor(QByteArray(kGlyphSvg), QColor(255, 0, 0), 12);
    EXPECT_TRUE(recolored.contains("stroke-width=\"2.25\""));
}

TEST_F(ThemedIconTest, IconRendersAtTheRequestedSize)
{
    const QIcon icon = ThemedIcon::icon(glyphPath, 24);
    const QPixmap small = icon.pixmap(QSize(13, 13), 1., QIcon::Normal, QIcon::Off);
    const QPixmap large = icon.pixmap(QSize(36, 36), 1., QIcon::Normal, QIcon::Off);

    EXPECT_EQ(13, small.width());
    EXPECT_EQ(36, large.width());
}

TEST_F(ThemedIconTest, TwoGlyphIconDrawsOnStateFromItsOwnFile)
{
    const QString onPath = glyphPath + QString::fromUtf8(".on.svg");
    {
        QFile file(onPath);
        ASSERT_TRUE(file.open(QIODevice::WriteOnly));
        file.write("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"24\" height=\"24\" viewBox=\"0 0 24 24\" "
                   "fill=\"none\" stroke=\"currentColor\" stroke-width=\"2\"><path d=\"M1 1h22v22H1z\"/></svg>");
    }
    const QIcon icon = ThemedIcon::icon(glyphPath, onPath, 24);
    const QImage off = icon.pixmap(QSize(24, 24), 1., QIcon::Normal, QIcon::Off).toImage();
    const QImage on = icon.pixmap(QSize(24, 24), 1., QIcon::Normal, QIcon::On).toImage();

    ASSERT_FALSE(off.isNull());
    ASSERT_FALSE(on.isNull());
    EXPECT_NE(off, on);
    // The corner of the square is drawn only by the On glyph.
    EXPECT_EQ(0, off.pixelColor(1, 1).alpha());
    EXPECT_GT(on.pixelColor(1, 1).alpha(), 0);
}

namespace {
const int kNodeIconLogicalSize = 20;

// Paints item as the node graph does at a zoom of scale, into a device with the given pixel ratio.
void
paintNodeIcon(NodeGraphPixmapItem& item,
              double scale,
              double dpr = 1.)
{
    QImage image(256, 256, QImage::Format_ARGB32_Premultiplied);
    image.setDevicePixelRatio(dpr);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    painter.translate(3.3, 7.7);
    painter.scale(scale, scale);
    QStyleOptionGraphicsItem option;
    item.paint(&painter, &option, 0);
}
} // anon namespace

TEST_F(ThemedIconTest, NodeIconDrawsAtItsOnScreenDeviceSize)
{
    const double scales[] = { 0.5, 1., 2., 5., 10. };

    for (double scale : scales) {
        QPixmapCache::clear();
        NodeGraphPixmapItem first(0, 0);
        NodeGraphPixmapItem second(0, 0);
        ASSERT_TRUE(first.setSvgIcon(glyphPath, kNodeIconLogicalSize));
        ASSERT_TRUE(second.setSvgIcon(glyphPath, kNodeIconLogicalSize));
        EXPECT_EQ(QRectF(0, 0, kNodeIconLogicalSize, kNodeIconLogicalSize), first.boundingRect());

        const int expected = (int)std::lround(kNodeIconLogicalSize * scale);
        paintNodeIcon(first, scale);
        EXPECT_EQ(expected, first.lastDrawnSvgDeviceSize()) << "scale " << scale;

        const int rendersBefore = ThemedIcon::svgRenderCount();
        paintNodeIcon(second, scale);
        EXPECT_EQ(expected, second.lastDrawnSvgDeviceSize()) << "scale " << scale;
        EXPECT_EQ(rendersBefore, ThemedIcon::svgRenderCount()) << "scale " << scale;
    }
}

TEST_F(ThemedIconTest, NodeIconRenderIsCappedAtHighZoom)
{
    NodeGraphPixmapItem item(0, 0);
    ASSERT_TRUE(item.setSvgIcon(glyphPath, kNodeIconLogicalSize));

    paintNodeIcon(item, 40.);
    EXPECT_EQ(NodeGraphPixmapItem::maximumSvgRenderPx(), item.lastDrawnSvgDeviceSize());
}

TEST_F(ThemedIconTest, NodeIconFollowsTheDevicePixelRatio)
{
    NodeGraphPixmapItem item(0, 0);
    ASSERT_TRUE(item.setSvgIcon(glyphPath, kNodeIconLogicalSize));

    paintNodeIcon(item, 1., 1.5);
    EXPECT_EQ(30, item.lastDrawnSvgDeviceSize());
}

TEST_F(ThemedIconTest, NodeIconKeepsItsLastRenderUntilTheZoomSettles)
{
    QPixmapCache::clear();
    NodeGraphPixmapItem item(0, 0);
    ASSERT_TRUE(item.setSvgIcon(glyphPath, kNodeIconLogicalSize));

    paintNodeIcon(item, 1.);
    ASSERT_EQ(20, item.lastDrawnSvgDeviceSize());

    const int rendersBefore = ThemedIcon::svgRenderCount();
    paintNodeIcon(item, 3.);
    paintNodeIcon(item, 4.);
    EXPECT_EQ(20, item.lastDrawnSvgDeviceSize());
    EXPECT_EQ(rendersBefore, ThemedIcon::svgRenderCount());

    NodeGraphPixmapItem::settlePendingIcons();
    paintNodeIcon(item, 4.);
    EXPECT_EQ(80, item.lastDrawnSvgDeviceSize());
}

TEST_F(ThemedIconTest, NodeIconFirstPaintedMidZoomStandsInWithItsUnzoomedRender)
{
    QPixmapCache::clear();
    NodeGraphPixmapItem zooming(0, 0);
    ASSERT_TRUE(zooming.setSvgIcon(glyphPath, kNodeIconLogicalSize));
    paintNodeIcon(zooming, 1.);
    paintNodeIcon(zooming, 3.);

    NodeGraphPixmapItem late(0, 0);
    ASSERT_TRUE(late.setSvgIcon(glyphPath, kNodeIconLogicalSize));
    const int rendersBefore = ThemedIcon::svgRenderCount();
    paintNodeIcon(late, 4.);
    EXPECT_EQ(20, late.lastDrawnSvgDeviceSize());
    EXPECT_EQ(rendersBefore, ThemedIcon::svgRenderCount());

    NodeGraphPixmapItem::settlePendingIcons();
    paintNodeIcon(late, 4.);
    EXPECT_EQ(80, late.lastDrawnSvgDeviceSize());

    NodeGraphPixmapItem afterSettle(0, 0);
    ASSERT_TRUE(afterSettle.setSvgIcon(glyphPath, kNodeIconLogicalSize));
    paintNodeIcon(afterSettle, 5.);
    EXPECT_EQ(100, afterSettle.lastDrawnSvgDeviceSize());
}

TEST_F(ThemedIconTest, NodeIconRejectsAMissingSvg)
{
    NodeGraphPixmapItem item(0, 0);

    EXPECT_FALSE(item.setSvgIcon(glyphPath + QString::fromUtf8(".missing.svg"), kNodeIconLogicalSize));
    EXPECT_FALSE(item.hasSvgIcon());
}

namespace {
double
contrastRatio(const QColor& a,
              const QColor& b)
{
    const double la = ThemedIcon::relativeLuminance(a);
    const double lb = ThemedIcon::relativeLuminance(b);

    return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
}

const QColor kDarkBackground(0x30, 0x30, 0x30);
const QColor kMidLightBackground(0x76, 0x76, 0x76);
const QColor kMidDarkBackground(0x75, 0x75, 0x75);
const QColor kLightBackground(0xe0, 0xe0, 0xe0);
} // anon namespace

TEST(ThemedIcon, LineVariantFollowsTheBackgroundLuminance)
{
    EXPECT_EQ(ThemedIcon::eLineVariantLight, ThemedIcon::lineVariantFor(kDarkBackground));
    EXPECT_EQ(ThemedIcon::eLineVariantLight, ThemedIcon::lineVariantFor(kMidDarkBackground));
    EXPECT_EQ(ThemedIcon::eLineVariantDark, ThemedIcon::lineVariantFor(kMidLightBackground));
    EXPECT_EQ(ThemedIcon::eLineVariantDark, ThemedIcon::lineVariantFor(kLightBackground));
    EXPECT_EQ(QColor(255, 255, 255), ThemedIcon::contrastingLineColor(kDarkBackground));
    EXPECT_EQ(QColor(0, 0, 0), ThemedIcon::contrastingLineColor(kLightBackground));
}

TEST(ThemedIcon, ChosenLineVariantContrastsAtLeastAsWellAsTheOther)
{
    for (int r = 0; r < 256; r += 15) {
        for (int g = 0; g < 256; g += 15) {
            for (int b = 0; b < 256; b += 15) {
                const QColor background(r, g, b);
                const ThemedIcon::LineVariantEnum chosen = ThemedIcon::lineVariantFor(background);
                const ThemedIcon::LineVariantEnum other = (chosen == ThemedIcon::eLineVariantLight) ? ThemedIcon::eLineVariantDark : ThemedIcon::eLineVariantLight;
                EXPECT_GE(contrastRatio(ThemedIcon::lineVariantColor(chosen), background) + 1e-9,
                          contrastRatio(ThemedIcon::lineVariantColor(other), background))
                    << background.name().toStdString();
            }
        }
    }
}

TEST(ThemedIcon, DisabledLinesStayVisibleOnEveryBackground)
{
    const QColor backgrounds[] = { kDarkBackground, kMidDarkBackground, kMidLightBackground, kLightBackground };

    for (const QColor& background : backgrounds) {
        const QColor line = ThemedIcon::contrastingLineColor(background);
        const QColor disabled = ThemedIcon::disabledLineColor(background);
        const double enabledContrast = contrastRatio(line, background);
        const double disabledContrast = contrastRatio(disabled, background);
        EXPECT_GE(disabledContrast, 1.5) << background.name().toStdString();
        EXPECT_LT(disabledContrast, enabledContrast) << background.name().toStdString();
        const bool lighterThanBackground = ThemedIcon::relativeLuminance(disabled) > ThemedIcon::relativeLuminance(background);
        EXPECT_EQ(ThemedIcon::lineVariantFor(background) == ThemedIcon::eLineVariantLight, lighterThanBackground)
            << background.name().toStdString();
    }
}

TEST_F(ThemedIconAccentTest, DisabledIconOverANodeColourDimsTowardsThatColour)
{
    const QColor backgrounds[] = { kDarkBackground, kMidDarkBackground, kMidLightBackground, kLightBackground };

    for (const QColor& background : backgrounds) {
        const QImage image = ThemedIcon::renderPixmap(glyphPath, 24, ThemedIcon::disabledLineColor(background), 1., background).toImage();
        ASSERT_FALSE(image.isNull());
        EXPECT_EQ(ThemedIcon::disabledLineColor(background).name(), image.pixelColor(kLinePixel).name());
        EXPECT_EQ(ThemedIcon::dimmedAccent(ThemedIcon::accentPalette().front(), background).name(), image.pixelColor(kAccentPixel).name());
    }
}

namespace {
QImage
paintNodeIconImage(NodeGraphPixmapItem& item)
{
    QImage image(64, 64, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    QStyleOptionGraphicsItem option;
    item.paint(&painter, &option, 0);

    return image;
}

// Inside the accent glyph's line-coloured strip and its accent block at kNodeIconLogicalSize.
const QPoint kNodeLinePixel(3, 10);
const QPoint kNodeAccentPixel(15, 10);
} // anon namespace

TEST_F(ThemedIconAccentTest, NodeIconLinesContrastWithWhatTheyAreDrawnOver)
{
    NodeGraphPixmapItem item(0, 0);
    ASSERT_TRUE(item.setSvgIcon(glyphPath, kNodeIconLogicalSize));

    EXPECT_EQ(ThemedIcon::themeTextColor(), item.svgLineColor());
    EXPECT_EQ(ThemedIcon::themeTextColor().name(), paintNodeIconImage(item).pixelColor(kNodeLinePixel).name());

    const QColor backgrounds[] = { kDarkBackground, kMidDarkBackground, kMidLightBackground, kLightBackground };
    for (const QColor& background : backgrounds) {
        item.setSvgBackground(background);
        const QImage image = paintNodeIconImage(item);
        EXPECT_EQ(ThemedIcon::contrastingLineColor(background).name(), image.pixelColor(kNodeLinePixel).name()) << background.name().toStdString();
        EXPECT_EQ(ThemedIcon::accentPalette().front().name(), image.pixelColor(kNodeAccentPixel).name()) << background.name().toStdString();
    }
}

TEST_F(ThemedIconAccentTest, NodeIconRendersAreSharedByLineVariant)
{
    NodeGraphPixmapItem dark(0, 0);
    NodeGraphPixmapItem darker(0, 0);
    NodeGraphPixmapItem light(0, 0);
    ASSERT_TRUE(dark.setSvgIcon(glyphPath, kNodeIconLogicalSize));
    ASSERT_TRUE(darker.setSvgIcon(glyphPath, kNodeIconLogicalSize));
    ASSERT_TRUE(light.setSvgIcon(glyphPath, kNodeIconLogicalSize));
    dark.setSvgBackground(kDarkBackground);
    darker.setSvgBackground(QColor(0x10, 0x10, 0x10));
    light.setSvgBackground(kLightBackground);

    paintNodeIconImage(dark);
    const int rendersBefore = ThemedIcon::svgRenderCount();
    paintNodeIconImage(darker);
    EXPECT_EQ(rendersBefore, ThemedIcon::svgRenderCount());
    paintNodeIconImage(light);
    EXPECT_EQ(rendersBefore + 1, ThemedIcon::svgRenderCount());
}

TEST_F(ThemedIconAccentTest, DisabledNodeIconDimsLinesAndAccentsTowardsItsBackground)
{
    NodeGraphPixmapItem item(0, 0);
    ASSERT_TRUE(item.setSvgIcon(glyphPath, kNodeIconLogicalSize));
    const QColor accent = ThemedIcon::accentPalette().front();

    item.setSvgDisabled(true);
    EXPECT_TRUE(item.isSvgDisabled());
    QImage image = paintNodeIconImage(item);
    EXPECT_EQ(ThemedIcon::themeDisabledColor().name(), image.pixelColor(kNodeLinePixel).name());
    EXPECT_EQ(ThemedIcon::dimmedAccent(accent, ThemedIcon::themeBaseColor()).name(), image.pixelColor(kNodeAccentPixel).name());

    const QColor backgrounds[] = { kDarkBackground, kMidDarkBackground, kMidLightBackground, kLightBackground };
    for (const QColor& background : backgrounds) {
        item.setSvgBackground(background);
        image = paintNodeIconImage(item);
        EXPECT_EQ(ThemedIcon::disabledLineColor(background).name(), image.pixelColor(kNodeLinePixel).name()) << background.name().toStdString();
        EXPECT_EQ(ThemedIcon::dimmedAccent(accent, background).name(), image.pixelColor(kNodeAccentPixel).name()) << background.name().toStdString();
    }

    item.setSvgDisabled(false);
    image = paintNodeIconImage(item);
    EXPECT_EQ(ThemedIcon::contrastingLineColor(kLightBackground).name(), image.pixelColor(kNodeLinePixel).name());
    EXPECT_EQ(accent.name(), image.pixelColor(kNodeAccentPixel).name());
}

TEST_F(ThemedIconAccentTest, DisabledNodeIconRendersAreCachedApartFromEnabledOnes)
{
    EXPECT_NE(ThemedIcon::devicePixmapCacheKey(glyphPath, kNodeIconLogicalSize, 20, Qt::white),
              ThemedIcon::devicePixmapCacheKey(glyphPath, kNodeIconLogicalSize, 20, Qt::white, kDarkBackground));
    EXPECT_NE(ThemedIcon::devicePixmapCacheKey(glyphPath, kNodeIconLogicalSize, 20, Qt::white, kDarkBackground),
              ThemedIcon::devicePixmapCacheKey(glyphPath, kNodeIconLogicalSize, 20, Qt::white, kMidDarkBackground));

    NodeGraphPixmapItem enabled(0, 0);
    NodeGraphPixmapItem disabled(0, 0);
    ASSERT_TRUE(enabled.setSvgIcon(glyphPath, kNodeIconLogicalSize));
    ASSERT_TRUE(disabled.setSvgIcon(glyphPath, kNodeIconLogicalSize));
    enabled.setSvgBackground(kMidDarkBackground);
    disabled.setSvgBackground(kMidDarkBackground);
    disabled.setSvgDisabled(true);

    const QImage enabledImage = paintNodeIconImage(enabled);
    const QImage disabledImage = paintNodeIconImage(disabled);
    EXPECT_NE(enabledImage.pixelColor(kNodeAccentPixel).name(), disabledImage.pixelColor(kNodeAccentPixel).name());
    EXPECT_NE(enabledImage.pixelColor(kNodeLinePixel).name(), disabledImage.pixelColor(kNodeLinePixel).name());
}
