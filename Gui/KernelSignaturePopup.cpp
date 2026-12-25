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

#include "KernelSignaturePopup.h"

#include <algorithm>

#include <QColor>
#include <QFont>
#include <QFontMetrics>
#include <QLabel>
#include <QPalette>
#include <QTextDocumentFragment>
#include <QToolTip>
#include <QVBoxLayout>

#include "Engine/Kernel/KernelCatalogue.h"

NATRON_NAMESPACE_ENTER

namespace {
const int kMinWidth = 320;
const int kMaxWidth = 720;
const int kMargin = 6;

QString
escaped(const std::string& s)
{
    return QString::fromStdString(s).toHtmlEscaped();
}

QString
parameterHtml(const KernelCatalogueParameter& p)
{
    QString s;
    if (p.output) {
        s += QString::fromUtf8("<i>out</i> ");
    }
    s += escaped(kernelTypeName(p.type) + " " + p.name);
    if (p.optional()) {
        s += escaped(" = " + p.defaultValue);
    }

    return s;
}

QString
colourName(const QColor& a,
           const QColor& b,
           double t)
{
    return QColor::fromRgbF(a.redF() + (b.redF() - a.redF()) * t,
                            a.greenF() + (b.greenF() - a.greenF()) * t,
                            a.blueF() + (b.blueF() - a.blueF()) * t)
        .name();
}
}

KernelSignaturePopup::KernelSignaturePopup(QWidget* parent)
    : QFrame(parent)
    , _label(new QLabel(this))
    , _function(0)
    , _argIndex(0)
    , _current(0)
    , _cycledTo(0)
{
    setObjectName(QString::fromUtf8("kernelSignaturePopup"));
    // A tool-tip window shows without activating, so the editor under it keeps the keyboard.
    setWindowFlags(Qt::ToolTip);
    setAttribute(Qt::WA_ShowWithoutActivating);
    setFocusPolicy(Qt::NoFocus);
    setFrameStyle(QFrame::Box | QFrame::Plain);
    setPalette(QToolTip::palette());
    setAutoFillBackground(true);
    _label->setObjectName(QString::fromUtf8("kernelSignatureText"));
    _label->setTextFormat(Qt::RichText);
    _label->setWordWrap(true);
    _label->setFocusPolicy(Qt::NoFocus);
    _label->setTextInteractionFlags(Qt::NoTextInteraction);
    _label->setForegroundRole(QPalette::ToolTipText);
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(kMargin, kMargin / 2, kMargin, kMargin / 2);
    layout->addWidget(_label);
}

KernelSignaturePopup::~KernelSignaturePopup()
{
}

QString
KernelSignaturePopup::signatureHtml(const KernelCatalogueFunction& function,
                                    const KernelCatalogueOverload& overload,
                                    int boldParam)
{
    QString s = escaped(kernelTypeName(overload.result) + " " + function.name) + QLatin1Char('(');
    const int count = int(overload.params.size());
    for (int i = 0; i < count; ++i) {
        if (i > 0) {
            s += QString::fromUtf8(", ");
        }
        const QString param = parameterHtml(overload.params[std::size_t(i)]);
        s += i == boldParam ? QString::fromUtf8("<b>") + param + QString::fromUtf8("</b>") : param;
    }
    if (overload.variadic) {
        if (count > 0) {
            s += QString::fromUtf8(", ");
        }
        const QString ellipsis = QString::fromUtf8("...");
        s += boldParam >= count ? QString::fromUtf8("<b>") + ellipsis + QString::fromUtf8("</b>") : ellipsis;
    }

    return s + QLatin1Char(')');
}

void
KernelSignaturePopup::setCall(const KernelCatalogueFunction& function,
                              const std::vector<const KernelCatalogueOverload*>& overloads,
                              std::size_t argIndex)
{
    if (_function != &function) {
        _cycledTo = 0;
    }
    _function = &function;
    _overloads = overloads;
    _argIndex = argIndex;
    _current = 0;
    if (_cycledTo) {
        const auto it = std::find(_overloads.begin(), _overloads.end(), _cycledTo);
        if (it == _overloads.end()) {
            _cycledTo = 0;
        } else {
            _current = int(it - _overloads.begin());
        }
    }
    render();
}

void
KernelSignaturePopup::reset()
{
    _function = 0;
    _overloads.clear();
    _cycledTo = 0;
    _current = 0;
}

void
KernelSignaturePopup::cycle(int step)
{
    const int count = overloadCount();
    if (count < 2) {
        return;
    }
    _current = ((_current + step) % count + count) % count;
    _cycledTo = _overloads[std::size_t(_current)];
    render();
}

QString
KernelSignaturePopup::richText() const
{
    return _label->text();
}

void
KernelSignaturePopup::render()
{
    if (!_function || _overloads.empty()) {
        _label->clear();

        return;
    }
    if (QWidget* editor = parentWidget()) {
        setFont(editor->font());
    }
    const QPalette tipPalette = QToolTip::palette();
    const QString dim = colourName(tipPalette.color(QPalette::ToolTipText), tipPalette.color(QPalette::ToolTipBase), 0.45);
    const int boldParam = int(_argIndex);
    QFont bold = font();
    bold.setBold(true);
    const QFontMetrics metrics(bold);
    int widest = 0;

    QString html;
    const int count = overloadCount();
    for (int i = 0; i < count; ++i) {
        const QString line = signatureHtml(*_function, *_overloads[std::size_t(i)], i == _current ? boldParam : -1);
        widest = std::max(widest, metrics.horizontalAdvance(QTextDocumentFragment::fromHtml(line).toPlainText()));
        html += QString::fromUtf8("<p style=\"margin:0; white-space:pre-wrap\">");
        if (i == _current) {
            html += line;
        } else {
            html += QString::fromUtf8("<span style=\"color:%1\">").arg(dim) + line + QString::fromUtf8("</span>");
        }
        html += QString::fromUtf8("</p>");
    }
    if (count > 1) {
        html += QString::fromUtf8("<p style=\"margin:0; color:%1\">").arg(dim)
            + tr("%1 of %2, Up/Down cycles").arg(_current + 1).arg(count).toHtmlEscaped()
            + QString::fromUtf8("</p>");
    }
    if (!_function->summary.empty()) {
        html += QString::fromUtf8("<hr><p style=\"margin:0\">") + escaped(_function->summary) + QString::fromUtf8("</p>");
    }
    const KernelCatalogueOverload& current = *_overloads[std::size_t(_current)];
    if (_argIndex < current.params.size()) {
        const KernelCatalogueParameter& p = current.params[_argIndex];
        if (!p.description.empty()) {
            html += QString::fromUtf8("<p style=\"margin-top:4px; margin-bottom:0\"><b>") + escaped(p.name)
                + QString::fromUtf8("</b>: ") + escaped(p.description) + QString::fromUtf8("</p>");
        }
    }

    _label->setFont(font());
    _label->setText(html);
    _label->setFixedWidth(qBound(kMinWidth, widest + 2 * kMargin, kMaxWidth));
    _label->setFixedHeight(_label->heightForWidth(_label->width()));
    adjustSize();
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_KernelSignaturePopup.cpp"
