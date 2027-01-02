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

#ifndef Gui_ThemedIcon_h
#define Gui_ThemedIcon_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <vector>

#include <QByteArray>
#include <QColor>
#include <QIcon>
#include <QImage>
#include <QLabel>
#include <QPixmap>
#include <QString>

NATRON_NAMESPACE_ENTER

/**
 * @brief Renders the vendored monochrome SVG glyphs (Gui/Resources/Icons/lucide and
 * Gui/Resources/Icons/natron) recoloured from the current theme, in place of a
 * pre-rasterised PNG.
 **/
class ThemedIcon {
public:
    // Lucide's vendored files keep their native stroke-width="2"; 1.5 reads better
    // at the sizes the UI actually draws these at, so every render thins it to this.
    static const double STROKE_WIDTH;

    static bool isSvgPath(const QString& path);

    /**
     * @brief Returns svgData with every "currentColor" token replaced by color's hex
     * value and every stroke-width="2" attribute replaced by STROKE_WIDTH. Exposed
     * standalone so it can be unit-tested without a QApplication.
     **/
    static QByteArray recolor(const QByteArray& svgData, const QColor& color);

    /**
     * @brief As above, with the stroke from strokeWidthFor(logicalSize).
     **/
    static QByteArray recolor(const QByteArray& svgData, const QColor& color, int logicalSize);

    /**
     * @brief As above, and when dimAccentsTowards is valid every accent is replaced by
     * dimmedAccent(accent, dimAccentsTowards), so a disabled glyph fades its accents along
     * with its lines. An invalid dimAccentsTowards leaves the accents as drawn.
     **/
    static QByteArray recolor(const QByteArray& svgData, const QColor& color, int logicalSize, const QColor& dimAccentsTowards);

    /**
     * @brief The only colours an icon SVG may use besides currentColor, written in the SVG
     * exactly as QColor::name() spells them (lowercase #rrggbb). They are drawn as they are
     * in every enabled state, whatever the theme, so they were chosen to keep both contrast
     * against the dark plugin-icon frame and a light theme base and a visible hue difference
     * from every default node category colour.
     **/
    static const std::vector<QColor>& accentPalette();

    static bool isAccentColor(const QColor& color);

    /**
     * @brief accent blended 40% into base, the rule themeDisabledColor() applies to text.
     **/
    static QColor dimmedAccent(const QColor& accent, const QColor& base);

    /**
     * @brief The stroke width, in the glyph's 24-unit grid, for a glyph drawn logicalSize px
     * tall. Below 18 px a fixed grid stroke would thin to well under a pixel on screen and the
     * glyph would look faint and smaller than its button, so the stroke keeps the on-screen
     * weight it has at 18 px instead.
     **/
    static double strokeWidthFor(int logicalSize);

    /**
     * @brief Loads the SVG at resourcePath, recolours it for color (dimming its accents
     * towards dimAccentsTowards when that is valid), and rasterizes it
     * into a logicalSize x logicalSize pixmap at the given device pixel ratio. The
     * returned pixmap's devicePixelRatio() is set to dpr, so callers can hand it
     * straight to QIcon/QLabel without further scaling.
     **/
    static QPixmap renderPixmap(const QString& resourcePath, int logicalSize, const QColor& color, double dpr, const QColor& dimAccentsTowards = QColor());

    /**
     * @brief renderPixmap() through QPixmapCache.
     **/
    static QPixmap cachedPixmap(const QString& resourcePath, int logicalSize, const QColor& color, double dpr, const QColor& dimAccentsTowards = QColor());

    /**
     * @brief Rasterizes the SVG at resourcePath into a deviceSize x deviceSize pixmap with a
     * device pixel ratio of 1, its stroke taken from strokeWidthFor(strokeLogicalSize) so the
     * line weight follows the size the glyph is laid out at, not the size it is magnified to.
     * Accents dim towards dimAccentsTowards when that is valid, as in recolor().
     * Returns a null pixmap when the file cannot be read or is not a valid SVG.
     **/
    static QPixmap renderDevicePixmap(const QString& resourcePath, int strokeLogicalSize, int deviceSize, const QColor& color, const QColor& dimAccentsTowards = QColor());

    /**
     * @brief renderDevicePixmap() through QPixmapCache.
     **/
    static QPixmap cachedDevicePixmap(const QString& resourcePath, int strokeLogicalSize, int deviceSize, const QColor& color, const QColor& dimAccentsTowards = QColor());

    /**
     * @brief Looks up a cachedDevicePixmap() result without rendering one.
     **/
    static bool findCachedDevicePixmap(const QString& resourcePath, int strokeLogicalSize, int deviceSize, const QColor& color, const QColor& dimAccentsTowards, QPixmap* pix);

    static QString devicePixmapCacheKey(const QString& resourcePath, int strokeLogicalSize, int deviceSize, const QColor& color, const QColor& dimAccentsTowards = QColor());

    /**
     * @brief How many SVG rasterizations renderPixmap() and renderDevicePixmap() have done,
     * for tests that check a cache is shared.
     **/
    static int svgRenderCount();

    /**
     * @brief Returns the current theme's text colour (Settings' "text" knob), as an
     * opaque 8-bit QColor. The stylesheet's text colour comes from here too, so icons
     * and text can never be converted differently.
     **/
    static QColor themeTextColor();

    /**
     * @brief Returns the current theme's selection colour (Settings' "selection" knob),
     * the same way themeTextColor() reads the text colour.
     **/
    static QColor themeSelectionColor();

    /**
     * @brief Returns the current theme's base (background) colour, the same way.
     **/
    static QColor themeBaseColor();

    /**
     * @brief The text colour blended 40% into the base colour: disabled icons and
     * disabled text. The blend is opaque, so it looks the same over any background.
     **/
    static QColor themeDisabledColor();

    /**
     * @brief The two line colours an icon drawn over a node's own colours can take, whatever
     * the theme: node colours do not follow the theme, so neither may the lines drawn on them.
     **/
    enum LineVariantEnum {
        eLineVariantLight,
        eLineVariantDark
    };

    // The WCAG 2 relative luminance of c, read as sRGB.
    static double relativeLuminance(const QColor& c);

    /**
     * @brief The variant that contrasts better with background, by the rule node labels use:
     * dark above a relative luminance of 0.179, where white and black give the same WCAG
     * contrast ratio, light at or below it.
     **/
    static LineVariantEnum lineVariantFor(const QColor& background);

    static QColor lineVariantColor(LineVariantEnum variant);

    static QColor contrastingLineColor(const QColor& background);

    /**
     * @brief contrastingLineColor(background) blended 40% into background, the rule
     * themeDisabledColor() applies to text, so a disabled icon keeps the contrast direction
     * of its enabled lines over any node colour instead of fading towards the theme base.
     * Its accents dim towards background too: pass background as dimAccentsTowards.
     **/
    static QColor disabledLineColor(const QColor& background);

    /**
     * @brief Returns the key a renderPixmap() result for resourcePath/logicalSize/color/dpr
     * is cached under. Every argument has to contribute: callers ask for the same path at
     * several sizes (e.g. 24 and 18 px) and colours (Normal vs. Disabled) at once, and a key
     * that dropped one of those would return another state's or size's pixmap.
     **/
    static QString pixmapCacheKey(const QString& resourcePath, int logicalSize, const QColor& color, double dpr, const QColor& dimAccentsTowards = QColor());

    /**
     * @brief The QIcon for resourcePath. It renders at whatever size the widget asks for
     * and reads the theme colours each time it is drawn, so it follows a theme change on
     * the next repaint: Normal/Off and Active in the text colour, On in the selection
     * colour, Disabled in themeDisabledColor(). Accents keep their palette colour in every
     * state but Disabled, where they are dimmed towards themeBaseColor(). logicalSize is
     * only the size reported by availableSizes().
     **/
    static QIcon icon(const QString& resourcePath, int logicalSize);

    /**
     * @brief As icon(), for a toggle whose two states have different shapes: Off draws
     * offPath and On draws onPath, both in the text colour, since the shape already
     * shows the state.
     **/
    static QIcon icon(const QString& offPath, const QString& onPath, int logicalSize);

    /**
     * @brief Scales source to fit logicalSize x logicalSize at dpr and paints every pixel in
     * color, keeping only the source's alpha: a raster icon's silhouette in a single tone.
     **/
    static QPixmap tintPixmap(const QImage& source, int logicalSize, const QColor& color, double dpr);

    /**
     * @brief icon()'s states for a raster (PNG) icon drawn through tintPixmap(), for a plugin
     * bundle's own grouping icon that would otherwise be the one coloured icon in the toolbox.
     **/
    static QIcon tintedIcon(const QString& rasterPath, int logicalSize);

    /**
     * @brief As icon(), drawn in the selection colour in every enabled state: a glyph
     * that marks something as active without being a checked button.
     **/
    static QIcon selectionIcon(const QString& resourcePath, int logicalSize);

    enum MessageGlyphEnum {
        eMessageGlyphInformation,
        eMessageGlyphWarning,
        eMessageGlyphError,
        eMessageGlyphQuestion
    };

    /**
     * @brief The themed glyph Natron draws for a message's severity, in place of the
     * platform's QStyle::SP_MessageBox* icons, whose look depends on the desktop theme.
     **/
    static QIcon messageIcon(MessageGlyphEnum kind, int logicalSize);

    /**
     * @brief Shows icon on label at logicalSize, and draws it again whenever the theme
     * changes. A QLabel holds a rendered pixmap rather than the icon, so without this it
     * would keep the old colours.
     **/
    static void setLabelIcon(QLabel* label, const QIcon& icon, int logicalSize);

    /**
     * @brief Calls fn after every theme change, for as long as context lives. For widgets
     * that keep rendered pixmaps of their own (cursors, textures, graphics items).
     **/
    static void connectThemeChanged(QObject* context, const std::function<void()>& fn);
};

NATRON_NAMESPACE_EXIT

#endif // Gui_ThemedIcon_h
