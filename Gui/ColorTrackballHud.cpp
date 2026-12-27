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

#include "ColorTrackballHud.h"

#include <algorithm>
#include <cmath>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QColor>
#include <QCoreApplication>
#include <QEvent>
#include <QFont>
#include <QFontMetrics>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QPaintEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPolygon>
#include <QRegion>
#include <QScreen>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/AppManager.h"
#include "Engine/Settings.h"

#include "Gui/ColorTrackballReveal.h"
#include "Gui/GuiApplicationManager.h"

NATRON_NAMESPACE_ENTER

namespace {
// Sizes before DPI scaling.
const double kFollowOffset = 16.;
// Half the usual 32 px crosshair cursor, plus a little air.
const double kPointerBadgeReach = 20.;
const double kPointerBadgeBlockGap = 8.;
const double kPillFontPx = 12.;
const double kPillPadX = 6.;
const double kPillPadY = 4.;
const double kTitleFontPx = 13.;
const double kHintFontPx = 11.;
const double kBlockPadX = 10.;
const double kBlockPadTop = 5.;
const double kBlockPadBottom = 8.;
const double kBlockRadius = 7.;
const double kTitleAdvance = 21.;
const double kKeyWidth = 18.;
const double kKeyHeight = 17.;
const double kKeyGap = 6.;
const double kKeyAdvance = 22.;
const double kHintAdvance = 16.;
const double kChipCaptionGap = 4.;
const double kChipTrailing = 2.;
const double kChipSpacing = 12.;
const double kValueFontPx = 17.;
const double kValueNameFontPx = 10.;
const double kValueNameGap = 5.;
const double kValueSpacing = 16.;
const double kValueLineAdvance = 27.;
const double kValueLineHeight = 24.;
const double kValueNameTop = 5.;
const double kValueNameHeight = 18.;
const double kReadoutPadX = 14.;
const double kReadoutPadY = 7.;

const QColor kTextColour(232, 232, 232);
const QColor kDimColour(170, 170, 170);
const QColor kKeyFill(40, 40, 40);
const QColor kKeyEdge(110, 110, 110);
const QColor kLitKeyText(20, 20, 20);

const ColorEditModeEnum kModes[4] = { eColorEditModeC, eColorEditModeS, eColorEditModeT, eColorEditModeV };

QString
hudText(const char* text)
{
    return QCoreApplication::translate("ColorTrackballHud", text);
}

QStringList
gearHints()
{
    return QStringList() << hudText("Ctrl 10x slower") << hudText("Shift 4x faster") << hudText("Ctrl+Shift 100x slower");
}

QString
gearSeparator()
{
    return QString::fromUtf8("   ");
}

QString
keyHints()
{
    return hudText("Esc/Enter: accept   Ctrl+up/down: switch knob");
}

QString
chromaHint()
{
    return hudText("Drag toward a hue to push the colour that way");
}

double
dpiY(double v)
{
    return appPTR ? TO_DPIY(v) : v;
}

QFont
pixelFont(const QFont& base,
          double px,
          bool bold)
{
    QFont f(base);

    f.setPixelSize(std::max(1, (int)std::lround(dpiY(px))));
    f.setBold(bold);

    return f;
}

QColor
selectionColour()
{
    if (appPTR && appPTR->getCurrentSettings()) {
        double r = 0.;
        double g = 0.;
        double b = 0.;

        appPTR->getCurrentSettings()->getSelectionColor(&r, &g, &b);

        QColor c;

        c.setRgbF(r, g, b);

        return c;
    }

    return QColor(247, 147, 30);
}

// One axis of colorTrackballHudFollowPosition: lo and hi bound the screen, hi exclusive.
int
followAxis(int cursor,
           int extent,
           int lo,
           int hi,
           int offset)
{
    int p = cursor + offset;

    if (p + extent > hi) {
        p = cursor - offset - extent;
    }
    if (p + extent > hi) {
        p = hi - extent;
    }
    if (p < lo) {
        p = lo;
    }

    return p;
}

bool
sameLayout(const ColorTrackballPointerBadgeRects& a,
           const ColorTrackballPointerBadgeRects& b)
{
    for (int i = 0; i < 4; ++i) {
        if (a.pills[i] != b.pills[i]) {
            return false;
        }
    }

    return (a.block == b.block) && (a.bounds == b.bounds);
}

void
paintPanel(QPainter& painter,
           const QRectF& rect,
           double radius)
{
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(QPen(colorTrackballHudEdge(), 1.0));
    painter.setBrush(colorTrackballHudFill());
    painter.drawRoundedRect(rect.adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);
}

double
valuesWidth(const QFont& base,
            const std::vector<ColorTrackballHudValue>& values,
            double valueFontPx = kValueFontPx)
{
    if (values.empty()) {
        return 0.;
    }

    const QFontMetricsF name(pixelFont(base, kValueNameFontPx, false));
    const QFontMetricsF value(pixelFont(base, valueFontPx, true));
    double w = dpiY(kValueSpacing) * (values.size() - 1);

    for (std::size_t i = 0; i < values.size(); ++i) {
        if (!values[i].name.isEmpty()) {
            w += name.horizontalAdvance(values[i].name) + dpiY(kValueNameGap);
        }
        w += value.horizontalAdvance(values[i].text);
    }

    return w;
}

// Names are drawn in nameTop..nameTop+nameHeight and numbers in valueTop..valueTop+valueHeight,
// both centred vertically there, starting at x.
void
paintValues(QPainter& painter,
            const QFont& base,
            const std::vector<ColorTrackballHudValue>& values,
            double x,
            double nameTop,
            double nameHeight,
            double valueTop,
            double valueHeight,
            double valueFontPx = kValueFontPx)
{
    const QFont nameFont = pixelFont(base, kValueNameFontPx, false);
    const QFont valueFont = pixelFont(base, valueFontPx, true);
    const QFontMetricsF name(nameFont);
    const QFontMetricsF value(valueFont);

    for (std::size_t i = 0; i < values.size(); ++i) {
        const ColorTrackballHudValue& v = values[i];

        painter.setOpacity(v.dimmed ? 0.4 : 1.0);
        if (!v.name.isEmpty()) {
            const double nw = name.horizontalAdvance(v.name);

            painter.setFont(nameFont);
            painter.setPen(kDimColour);
            painter.drawText(QRectF(x, nameTop, nw + 2.0, nameHeight), Qt::AlignLeft | Qt::AlignVCenter, v.name);
            x += nw + dpiY(kValueNameGap);
        }

        const double tw = value.horizontalAdvance(v.text);

        painter.setFont(valueFont);
        painter.setPen(kTextColour);
        painter.drawText(QRectF(x, valueTop, tw + 2.0, valueHeight), Qt::AlignLeft | Qt::AlignVCenter, v.text);
        x += tw + dpiY(kValueSpacing);
    }
    painter.setOpacity(1.0);
}
} // namespace

QString
colorEditModeKeyName(ColorEditModeEnum mode)
{
    switch (mode) {
    case eColorEditModeC:
        return QString::fromUtf8("C");
    case eColorEditModeS:
        return QString::fromUtf8("S");
    case eColorEditModeT:
        return QString::fromUtf8("T");
    case eColorEditModeV:
        return QString::fromUtf8("V");
    }

    return QString();
}

Qt::WindowFlags
colorTrackballFollowCursorWindowFlags()
{
    return Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::WindowTransparentForInput | Qt::WindowDoesNotAcceptFocus;
}

int
colorTrackballHudLitGear(double g)
{
    const double held[3] = { gear(true, false), gear(false, true), gear(true, true) };

    for (int i = 0; i < 3; ++i) {
        if (std::abs(g - held[i]) <= 1e-9 * std::max(1.0, held[i])) {
            return i;
        }
    }

    return -1;
}

int
colorTrackballHudValueDecimals(int knobDecimals,
                               bool isInt,
                               double g)
{
    if (isInt) {
        return 0;
    }

    const int slower = ((g > 0.) && (g < 1.)) ? (int)std::ceil(-std::log10(g) - 1e-9) : 0;

    return std::max(0, knobDecimals) + slower;
}

QString
colorTrackballHudFormatValue(double value,
                             int decimals)
{
    QString text = QString::number(value, 'f', std::max(0, decimals));

    if (text.startsWith(QLatin1Char('-'))) {
        bool allZero = true;

        for (int i = 1; i < text.size(); ++i) {
            if ((text[i] != QLatin1Char('0')) && (text[i] != QLatin1Char('.'))) {
                allZero = false;
                break;
            }
        }
        // A value that rounds to zero reads 0, not -0.
        text = allZero ? text.mid(1) : (QChar(0x2212) + text.mid(1));
    }

    return text;
}

QString
colorTrackballHudValueText(const std::vector<ColorTrackballHudValue>& values)
{
    QStringList parts;

    for (std::size_t i = 0; i < values.size(); ++i) {
        parts << (values[i].name.isEmpty() ? values[i].text : values[i].name + QString::fromUtf8(" ") + values[i].text);
    }

    return parts.join(QString::fromUtf8("   "));
}

bool
colorTrackballHudShowsPills(ColorTrackballHudLevelEnum level)
{
    return level != eColorTrackballHudLevelExpert;
}

QPoint
colorTrackballHudFollowPosition(const QPoint& cursor,
                                const QSize& hudSize,
                                const QRect& screen,
                                const QPoint& offset)
{
    if (screen.isEmpty()) {
        return cursor + offset;
    }

    return QPoint(followAxis(cursor.x(), hudSize.width(), screen.left(), screen.left() + screen.width(), offset.x()),
                  followAxis(cursor.y(), hudSize.height(), screen.top(), screen.top() + screen.height(), offset.y()));
}

QPoint
colorTrackballHudFollowOffset()
{
    const int offset = (int)std::lround(dpiY(kFollowOffset));

    return QPoint(offset, offset);
}

QRect
colorTrackballScreenRectAt(const QPoint& globalPos)
{
    QScreen* screen = QGuiApplication::screenAt(globalPos);

    if (!screen) {
        screen = QGuiApplication::primaryScreen();
    }

    return screen ? screen->geometry() : QRect();
}

int
colorTrackballPointerBadgeReach()
{
    return (int)std::lround(dpiY(kPointerBadgeReach));
}

int
colorTrackballPointerBadgeBlockGap()
{
    return (int)std::lround(dpiY(kPointerBadgeBlockGap));
}

ColorTrackballPointerBadgeRects
colorTrackballPointerBadgeLayout(int reach,
                                 const QSize pillSizes[4],
                                 const QSize& blockSize,
                                 int blockGap,
                                 const QPoint& followOffset)
{
    enum { eRight = 0,
           eLeft,
           eTop,
           eBottom };

    ColorTrackballPointerBadgeRects r;
    bool anyPill = false;

    for (int i = 0; i < 4; ++i) {
        anyPill = anyPill || !pillSizes[i].isEmpty();
    }
    if (!anyPill) {
        if (!blockSize.isEmpty()) {
            r.block = QRect(followOffset, blockSize);
        }
        r.bounds = r.block;

        return r;
    }

    // A side pill centred on the pointer's row reaches (h + 1) / 2 below it; the top and bottom
    // pills keep past that so their corners never meet the side pills'.
    int reachY = reach;

    for (int i : { eRight, eLeft }) {
        if (!pillSizes[i].isEmpty()) {
            reachY = std::max(reachY, (pillSizes[i].height() + 1) / 2);
        }
    }

    colorTrackballPlacePills(reach, reachY, pillSizes, r.pills);

    const QSize& bottom = pillSizes[eBottom];
    const int blockTop = (bottom.isEmpty() ? reachY : (reachY + bottom.height())) + blockGap;

    if (!blockSize.isEmpty()) {
        r.block = QRect(QPoint(-blockSize.width() / 2, blockTop), blockSize);
    }
    for (int i = 0; i < 4; ++i) {
        r.bounds = r.bounds.united(r.pills[i]);
    }
    r.bounds = r.bounds.united(r.block);

    return r;
}

QPoint
colorTrackballPointerHudPosition(const QPoint& cursor,
                                 const ColorTrackballPointerBadgeRects& rects,
                                 const QRect& screen)
{
    bool anyPill = false;

    for (int i = 0; i < 4; ++i) {
        anyPill = anyPill || !rects.pills[i].isNull();
    }
    if (!anyPill) {
        return colorTrackballHudFollowPosition(cursor, rects.bounds.size(), screen, rects.bounds.topLeft());
    }

    return colorTrackballRevealPosition(cursor, -rects.bounds.topLeft(), rects.bounds.size(), screen);
}

QRegion
colorTrackballRoundedRegion(const QRect& rect,
                            double radius)
{
    QPainterPath path;

    path.addRoundedRect(QRectF(rect), radius, radius);

    return QRegion(path.toFillPolygon().toPolygon());
}

double
colorTrackballHudBlockRadius()
{
    return dpiY(kBlockRadius);
}

void
colorTrackballPlacePills(int sideReach,
                         int verticalReach,
                         const QSize sizes[4],
                         QRect rects[4])
{
    const QSize& right = sizes[0];
    const QSize& left = sizes[1];
    const QSize& top = sizes[2];
    const QSize& bottom = sizes[3];

    rects[0] = right.isEmpty() ? QRect() : QRect(QPoint(sideReach, -right.height() / 2), right);
    rects[1] = left.isEmpty() ? QRect() : QRect(QPoint(-sideReach - left.width(), -left.height() / 2), left);
    rects[2] = top.isEmpty() ? QRect() : QRect(QPoint(-top.width() / 2, -verticalReach - top.height()), top);
    rects[3] = bottom.isEmpty() ? QRect() : QRect(QPoint(-bottom.width() / 2, verticalReach), bottom);
}

bool
colorTrackballSetPillTexts(ColorTrackballPill* const pills[4],
                           const ColorTrackballRevealLabels& labels)
{
    const QString texts[4] = { labels.right, labels.left, labels.top, labels.bottom };
    bool changed = false;

    for (int i = 0; i < 4; ++i) {
        if ((pills[i]->text() != texts[i]) || (pills[i]->isHidden() != texts[i].isEmpty())) {
            pills[i]->setText(texts[i]);
            pills[i]->setVisible(!texts[i].isEmpty());
            changed = true;
        }
    }

    return changed;
}

QRegion
colorTrackballPillsRegion(const ColorTrackballPill* const pills[4])
{
    QRegion region;

    for (int i = 0; i < 4; ++i) {
        if (!pills[i]->isHidden()) {
            region = region.united(colorTrackballRoundedRegion(pills[i]->geometry(), 0.5 * pills[i]->height()));
        }
    }

    return region;
}

QColor
colorTrackballHudFill()
{
    return QColor(26, 26, 26);
}

QColor
colorTrackballHudEdge()
{
    return QColor(58, 58, 58);
}

QColor
colorTrackballHudAccent()
{
    return selectionColour();
}

ColorTrackballPill::ColorTrackballPill(QWidget* parent)
    : QWidget(parent)
    , _text()
{
    setAttribute(Qt::WA_TransparentForMouseEvents, true);
    // Rounded panels leave their corners unpainted, where the application style sheet's
    // QWidget background would otherwise show.
    setAttribute(Qt::WA_NoSystemBackground, true);
    setFocusPolicy(Qt::NoFocus);
}

ColorTrackballPill::~ColorTrackballPill()
{
}

void
ColorTrackballPill::setText(const QString& text)
{
    _text = text;
    setProperty("trackballPillText", text);
    resize(sizeHint());
    update();
}

QSize
ColorTrackballPill::sizeHint() const
{
    const QFontMetrics fm(pixelFont(font(), kPillFontPx, false));

    return QSize(fm.horizontalAdvance(_text) + (int)std::ceil(2.0 * dpiY(kPillPadX)), fm.height() + (int)std::ceil(2.0 * dpiY(kPillPadY)));
}

void
ColorTrackballPill::paintEvent(QPaintEvent* /*e*/)
{
    QPainter painter(this);

    paintPanel(painter, QRectF(rect()), 0.5 * height());
    painter.setFont(pixelFont(font(), kPillFontPx, false));
    painter.setPen(kTextColour);
    painter.drawText(rect(), Qt::AlignCenter, _text);
}

ColorTrackballReadoutBox::ColorTrackballReadoutBox(QWidget* parent)
    : QWidget(parent)
    , _values()
    , _minimumBoxWidth(0.)
    , _valueFontPx(kValueFontPx)
    , _strokeWidth(0)
{
    setAttribute(Qt::WA_TransparentForMouseEvents, true);
    setAttribute(Qt::WA_ShowWithoutActivating, true);
    setAttribute(Qt::WA_NoSystemBackground, true);
    setFocusPolicy(Qt::NoFocus);
    setObjectName(QString::fromUtf8("ColorTrackballReadoutBox"));
    setValues(_values, false);
}

ColorTrackballReadoutBox::~ColorTrackballReadoutBox()
{
}

void
ColorTrackballReadoutBox::setValues(const std::vector<ColorTrackballHudValue>& values,
                                    bool strokeActive)
{
    _values = values;
    setProperty("trackballHudValue", colorTrackballHudValueText(values));
    if (!strokeActive) {
        _strokeWidth = 0;
    }

    const QSize s = sizeHint();

    if (strokeActive) {
        _strokeWidth = s.width();
    }
    if (s != size()) {
        resize(s);
    }
    update();
}

void
ColorTrackballReadoutBox::setMinimumBoxWidth(double width)
{
    _minimumBoxWidth = width;
    setValues(_values, _strokeWidth > 0);
}

void
ColorTrackballReadoutBox::setValueFontPx(double px)
{
    if (px != _valueFontPx) {
        _valueFontPx = px;
        // Mid-stroke the box keeps the width it reached; it only narrows once the stroke ends.
        setValues(_values, _strokeWidth > 0);
    }
}

QSize
ColorTrackballReadoutBox::sizeHint() const
{
    const double content = valuesWidth(font(), _values, _valueFontPx);
    int w = (int)std::ceil(content + 2.0 * dpiY(kReadoutPadX));

    w = std::max(w, (int)std::ceil(dpiY(_minimumBoxWidth)));
    w = std::max(w, _strokeWidth);

    return QSize(w, (int)std::ceil(dpiY(_valueFontPx + 2.0 * kReadoutPadY)));
}

void
ColorTrackballReadoutBox::paintEvent(QPaintEvent* /*e*/)
{
    QPainter painter(this);

    paintPanel(painter, QRectF(rect()), dpiY(kBlockRadius));

    const double content = valuesWidth(font(), _values, _valueFontPx);

    paintValues(painter, font(), _values, 0.5 * (width() - content), 0.0, height(), 0.0, height(), _valueFontPx);
}

ColorTrackballHudBlock::ColorTrackballHudBlock(QWidget* parent)
    : QWidget(parent)
    , _state()
    , _valueLineShown(true)
    , _strokeWidth(0)
{
    setAttribute(Qt::WA_TransparentForMouseEvents, true);
    setAttribute(Qt::WA_ShowWithoutActivating, true);
    setAttribute(Qt::WA_NoSystemBackground, true);
    setFocusPolicy(Qt::NoFocus);
    setObjectName(QString::fromUtf8("ColorTrackballHudBlock"));
    applyState();
}

ColorTrackballHudBlock::~ColorTrackballHudBlock()
{
}

void
ColorTrackballHudBlock::setState(const ColorTrackballHudState& state)
{
    _state = state;
    applyState();
}

void
ColorTrackballHudBlock::setValueLineShown(bool shown)
{
    if (shown == _valueLineShown) {
        return;
    }
    _valueLineShown = shown;
    applyState();
}

void
ColorTrackballHudBlock::applyState()
{
    // For scripts, which see this as a plain QWidget.
    setProperty("trackballHudKnob", _state.knobLabel);
    setProperty("trackballHudMode", colorEditModeKeyName(_state.mode));
    setProperty("trackballHudValue", showsValues() ? colorTrackballHudValueText(_state.values) : QString());
    if (!_state.strokeActive) {
        _strokeWidth = 0;
    }

    const QSize s = sizeHint();

    if (_state.strokeActive) {
        _strokeWidth = s.width();
    }
    if (s != size()) {
        resize(s);
    }
    update();
}

bool
ColorTrackballHudBlock::showsValues() const
{
    return _valueLineShown && !_state.values.empty();
}

bool
ColorTrackballHudBlock::showsKeys() const
{
    return (_state.level != eColorTrackballHudLevelExpert) || !_state.modeGraphicShown;
}

bool
ColorTrackballHudBlock::showsRate() const
{
    return isValueLayout() && (_state.level != eColorTrackballHudLevelExpert);
}

bool
ColorTrackballHudBlock::showsChroma() const
{
    return !isValueLayout() && (_state.mode == eColorEditModeC) && (_state.level != eColorTrackballHudLevelExpert);
}

bool
ColorTrackballHudBlock::showsBasicHints() const
{
    return _state.level == eColorTrackballHudLevelBasic;
}

QStringList
ColorTrackballHudBlock::lines() const
{
    QStringList out;

    out << _state.knobLabel;
    if (showsValues()) {
        out << colorTrackballHudValueText(_state.values);
    }
    if (showsKeys()) {
        if (isValueLayout()) {
            for (std::size_t r = 0; r < _state.chipRows.size(); ++r) {
                QStringList chips;

                for (std::size_t i = 0; i < _state.chipRows[r].size(); ++i) {
                    const ColorTrackballHudChip& chip = _state.chipRows[r][i];

                    chips << (chip.caption.isEmpty() ? chip.key : chip.key + QString::fromUtf8(" ") + chip.caption);
                }
                out << chips.join(QString::fromUtf8("   "));
            }
        } else {
            QStringList keys;

            for (ColorEditModeEnum m : kModes) {
                keys << colorEditModeKeyName(m);
            }
            out << keys.join(QString::fromUtf8(" "));
        }
    }
    if (showsRate()) {
        out << _state.rateLine;
    }
    if (showsBasicHints()) {
        out << gearHints().join(gearSeparator());
    }
    if (showsChroma()) {
        out << chromaHint();
    }
    if (showsBasicHints()) {
        out << keyHints();
    }
    if (!_state.endOfListMessage.isEmpty()) {
        out << _state.endOfListMessage;
    }

    return out;
}

bool
ColorTrackballHudBlock::isValueLayout() const
{
    return !_state.chipRows.empty();
}

double
ColorTrackballHudBlock::chipWidth(const ColorTrackballHudChip& chip) const
{
    const QFontMetricsF metrics(pixelFont(font(), kHintFontPx, chip.lit));
    double w = dpiY(kKeyWidth + kChipTrailing);

    if (!chip.caption.isEmpty()) {
        w += dpiY(kChipCaptionGap) + metrics.horizontalAdvance(chip.caption);
    }

    return w;
}

double
ColorTrackballHudBlock::chipRowWidth(const std::vector<ColorTrackballHudChip>& row) const
{
    if (row.empty()) {
        return 0.;
    }

    double w = dpiY(kChipSpacing) * (row.size() - 1);

    for (std::size_t i = 0; i < row.size(); ++i) {
        w += chipWidth(row[i]);
    }

    return w;
}

int
ColorTrackballHudBlock::litGear() const
{
    return colorTrackballHudLitGear(_state.gear);
}

QSize
ColorTrackballHudBlock::sizeHint() const
{
    const QFontMetrics title(pixelFont(font(), kTitleFontPx, true));
    const QFontMetrics hint(pixelFont(font(), kHintFontPx, false));
    int w = title.horizontalAdvance(_state.knobLabel);
    double h = kBlockPadTop + kTitleAdvance + kBlockPadBottom;

    if (showsValues()) {
        w = std::max(w, (int)std::ceil(valuesWidth(font(), _state.values)));
        h += kValueLineAdvance;
    }
    if (showsKeys()) {
        if (isValueLayout()) {
            for (std::size_t r = 0; r < _state.chipRows.size(); ++r) {
                w = std::max(w, (int)std::ceil(chipRowWidth(_state.chipRows[r])));
            }
            h += _state.chipRows.size() * kKeyAdvance;
        } else {
            w = std::max(w, (int)std::ceil(dpiY(4 * kKeyWidth + 3 * kKeyGap)));
            h += kKeyAdvance;
        }
    }
    if (showsRate()) {
        w = std::max(w, hint.horizontalAdvance(_state.rateLine));
        h += kHintAdvance;
    }
    if (showsBasicHints()) {
        w = std::max(w, hint.horizontalAdvance(gearHints().join(gearSeparator())));
        w = std::max(w, hint.horizontalAdvance(keyHints()));
        h += 2 * kHintAdvance;
    }
    if (showsChroma()) {
        w = std::max(w, hint.horizontalAdvance(chromaHint()));
        h += kHintAdvance;
    }
    if (!_state.endOfListMessage.isEmpty()) {
        w = std::max(w, hint.horizontalAdvance(_state.endOfListMessage));
        h += kHintAdvance;
    }
    w += (int)std::ceil(2.0 * dpiY(kBlockPadX));

    return QSize(std::max(w, _strokeWidth), (int)std::ceil(dpiY(h)));
}

void
ColorTrackballHudBlock::paintEvent(QPaintEvent* /*e*/)
{
    QPainter painter(this);
    const QColor accent = selectionColour();
    const QFont titleFont = pixelFont(font(), kTitleFontPx, true);
    const QFont hintFont = pixelFont(font(), kHintFontPx, false);
    const QFont litFont = pixelFont(font(), kHintFontPx, true);
    const double cx = 0.5 * width();
    double y = dpiY(kBlockPadTop);

    paintPanel(painter, QRectF(rect()), dpiY(kBlockRadius));

    painter.setFont(titleFont);
    painter.setPen(kTextColour);
    painter.drawText(QRectF(0.0, y, width(), dpiY(kTitleAdvance)), Qt::AlignHCenter | Qt::AlignTop, _state.knobLabel);
    y += dpiY(kTitleAdvance);

    if (showsValues()) {
        const double content = valuesWidth(font(), _state.values);

        paintValues(painter, font(), _state.values, cx - 0.5 * content, y + dpiY(kValueNameTop), dpiY(kValueNameHeight), y, dpiY(kValueLineHeight));
        y += dpiY(kValueLineAdvance);
    }

    const double kw = dpiY(kKeyWidth);
    const double kh = dpiY(kKeyHeight);
    const double gap = dpiY(kKeyGap);

    if (showsKeys() && isValueLayout()) {
        for (std::size_t r = 0; r < _state.chipRows.size(); ++r) {
            const std::vector<ColorTrackballHudChip>& row = _state.chipRows[r];
            double chipX = cx - 0.5 * chipRowWidth(row);

            for (std::size_t i = 0; i < row.size(); ++i) {
                const ColorTrackballHudChip& chip = row[i];
                const QRectF key(chipX, y, kw, kh);

                painter.setOpacity(chip.dimmed ? 0.4 : 1.0);
                painter.setPen(chip.lit ? QPen(Qt::NoPen) : QPen(kKeyEdge, 1.0));
                painter.setBrush(chip.lit ? accent : kKeyFill);
                painter.drawRoundedRect(key.adjusted(0.5, 0.5, -0.5, -0.5), dpiY(3.0), dpiY(3.0));
                painter.setFont(litFont);
                painter.setPen(chip.lit ? kLitKeyText : kDimColour);
                painter.drawText(key, Qt::AlignCenter, chip.key);
                if (!chip.caption.isEmpty()) {
                    painter.setFont(chip.lit ? litFont : hintFont);
                    painter.setPen(chip.lit ? accent : kDimColour);
                    painter.drawText(QRectF(chipX + kw + dpiY(kChipCaptionGap), y, width(), kh), Qt::AlignLeft | Qt::AlignVCenter, chip.caption);
                }
                painter.setOpacity(1.0);
                chipX += chipWidth(chip) + dpiY(kChipSpacing);
            }
            y += dpiY(kKeyAdvance);
        }
    } else if (showsKeys()) {
        double kx = cx - 0.5 * (4 * kw + 3 * gap);

        painter.setFont(litFont);
        for (ColorEditModeEnum m : kModes) {
            const bool isLit = (m == _state.mode);
            const QRectF key(kx, y, kw, kh);

            painter.setPen(isLit ? QPen(Qt::NoPen) : QPen(kKeyEdge, 1.0));
            painter.setBrush(isLit ? accent : kKeyFill);
            painter.drawRoundedRect(key.adjusted(0.5, 0.5, -0.5, -0.5), dpiY(3.0), dpiY(3.0));
            painter.setPen(isLit ? kLitKeyText : kDimColour);
            painter.drawText(key, Qt::AlignCenter, colorEditModeKeyName(m));
            kx += kw + gap;
        }
        y += dpiY(kKeyAdvance);
    }

    QStringList rest;

    if (showsRate()) {
        rest << _state.rateLine;
    }
    if (showsBasicHints()) {
        rest << gearHints().join(gearSeparator());
    }
    if (showsChroma()) {
        rest << chromaHint();
    }
    if (showsBasicHints()) {
        rest << keyHints();
    }
    if (!_state.endOfListMessage.isEmpty()) {
        rest << _state.endOfListMessage;
    }
    painter.setFont(hintFont);
    painter.setPen(kDimColour);
    for (const QString& line : rest) {
        painter.drawText(QRectF(0.0, y, width(), dpiY(kHintAdvance)), Qt::AlignHCenter | Qt::AlignTop, line);
        y += dpiY(kHintAdvance);
    }
}

ColorTrackballPointerHud::ColorTrackballPointerHud()
    : QWidget(nullptr, colorTrackballFollowCursorWindowFlags())
    , _pills()
    , _block(nullptr)
    , _layout()
    , _laidOut(false)
    , _cursor()
    , _followsCursor(false)
{
    setAttribute(Qt::WA_TranslucentBackground, true);
    setAttribute(Qt::WA_ShowWithoutActivating, true);
    setAttribute(Qt::WA_TransparentForMouseEvents, true);
    setFocusPolicy(Qt::NoFocus);
    setObjectName(QString::fromUtf8("ColorTrackballHudWindow"));

    const char* pillNames[4] = { "ColorTrackballPointerPillRight", "ColorTrackballPointerPillLeft", "ColorTrackballPointerPillTop", "ColorTrackballPointerPillBottom" };

    for (int i = 0; i < 4; ++i) {
        _pills[i] = new ColorTrackballPill(this);
        _pills[i]->setObjectName(QString::fromUtf8(pillNames[i]));
        _pills[i]->hide();
    }
    _block = new ColorTrackballHudBlock(this);
    setState(_block->getState());
}

ColorTrackballPointerHud::~ColorTrackballPointerHud()
{
}

ColorTrackballPill*
ColorTrackballPointerHud::getPill(int index) const
{
    return ((index >= 0) && (index < 4)) ? _pills[index] : nullptr;
}

void
ColorTrackballPointerHud::setContent(const ColorTrackballRevealLabels& labels,
                                     const ColorTrackballHudState& state)
{
    colorTrackballSetPillTexts(_pills, colorTrackballHudShowsPills(state.level) ? labels : ColorTrackballRevealLabels());
    setState(state);
}

void
ColorTrackballPointerHud::setState(const ColorTrackballHudState& state)
{
    ColorTrackballHudState pointerState = state;

    // This window only shows while no mode graphic is up.
    pointerState.modeGraphicShown = false;
    _block->setState(pointerState);
    relayout();
}

void
ColorTrackballPointerHud::followCursorTo(const QPoint& globalCursor)
{
    _cursor = globalCursor;
    _followsCursor = true;
    move(colorTrackballPointerHudPosition(globalCursor, _layout, colorTrackballScreenRectAt(globalCursor)));
}

void
ColorTrackballPointerHud::relayout()
{
    QSize pillSizes[4];

    for (int i = 0; i < 4; ++i) {
        if (!_pills[i]->isHidden()) {
            pillSizes[i] = _pills[i]->sizeHint();
        }
    }

    const ColorTrackballPointerBadgeRects layout = colorTrackballPointerBadgeLayout(colorTrackballPointerBadgeReach(), pillSizes, _block->size(), colorTrackballPointerBadgeBlockGap(), colorTrackballHudFollowOffset());

    // The controller re-sends the state on every stroke move, so the geometry and mask are
    // rebuilt only when the shape changes.
    if (_laidOut && sameLayout(layout, _layout)) {
        return;
    }
    _laidOut = true;

    const QPoint shift = -layout.bounds.topLeft();

    for (int i = 0; i < 4; ++i) {
        if (!layout.pills[i].isNull()) {
            _pills[i]->setGeometry(layout.pills[i].translated(shift));
        }
    }
    _block->setGeometry(layout.block.translated(shift));

    // Without a compositor the translucent background paints black, so only the shapes are let
    // through.
    QRegion mask = colorTrackballPillsRegion(_pills).united(colorTrackballRoundedRegion(_block->geometry(), colorTrackballHudBlockRadius()));

    _layout = layout;
    setFixedSize(layout.bounds.size());
    setMask(mask);
    if (_followsCursor) {
        followCursorTo(_cursor);
    }
    update();
}

WindowHighlightFrame::WindowHighlightFrame(QWidget* window)
    : QWidget(window)
    , _window(window)
{
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setAttribute(Qt::WA_NoSystemBackground);
    setAutoFillBackground(false);
    if (window) {
        window->installEventFilter(this);
    }
    syncToWindow();
    show();
    raise();
}

WindowHighlightFrame::~WindowHighlightFrame()
{
    if (_window) {
        _window->removeEventFilter(this);
    }
}

void
WindowHighlightFrame::syncToWindow()
{
    if (!_window) {
        return;
    }
    setGeometry(0, 0, _window->width(), _window->height());
}

bool
WindowHighlightFrame::eventFilter(QObject* watched,
                                  QEvent* event)
{
    if (watched == _window.data()) {
        switch (event->type()) {
        case QEvent::Resize:
        case QEvent::Move:
        case QEvent::Show:
        case QEvent::ChildAdded:
            syncToWindow();
            raise();
            break;
        default:
            break;
        }
    }

    return QWidget::eventFilter(watched, event);
}

void
WindowHighlightFrame::paintEvent(QPaintEvent* /*e*/)
{
    double r = 0.;
    double g = 0.;
    double b = 0.;

    appPTR->getCurrentSettings()->getSelectionColor(&r, &g, &b);

    QColor color;

    color.setRgbF(r, g, b);

    const int penWidth = 3;
    const int halfPen = penWidth / 2;
    QPainter painter(this);
    QPen pen(color);

    pen.setWidth(penWidth);
    painter.setPen(pen);
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(rect().adjusted(halfPen, halfPen, -(penWidth - halfPen), -(penWidth - halfPen)));
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_ColorTrackballHud.cpp"
