/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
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

#include "KnobGuiLensDiagram.h"

#include <QCheckBox>
#include <QEvent>
#include <QHBoxLayout>
#include <QMetaObject>
#include <QToolButton>
#include <QtConcurrentRun>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/TimeLine.h"

NATRON_NAMESPACE_ENTER

KnobGuiLensDiagram::KnobGuiLensDiagram(KnobIPtr knob,
                                       KnobGuiContainerI* container)
    : KnobGui(knob, container)
    , _knob(std::dynamic_pointer_cast<KnobLensDiagram>(knob))
    , _header()
    , _collapse()
    , _meridianToggle()
    , _diagram()
    , _watcher(new QFutureWatcher<Result>(this))
    , _queued()
    , _refreshPosted(false)
    , _generation(0)
    , _runningGeneration(0)
    , _running(false)
    , _listener(-1)
    , _valid(false)
    , _anamorphic(false)
    , _expanded(true)
    , _stale(true)
    , _hiddenByHolder(false)
{
    QObject::connect(_watcher, &QFutureWatcherBase::finished, this, [this]() {
        onJobFinished();
    });
}

KnobGuiLensDiagram::~KnobGuiLensDiagram()
{
    stopListening();
}

KnobIPtr
KnobGuiLensDiagram::getKnob() const
{
    return _knob.lock();
}

QWidget*
KnobGuiLensDiagram::getFullWidthRowWidget() const
{
    return _diagram.data();
}

LensDiagramWidget*
KnobGuiLensDiagram::getDiagramWidget() const
{
    return _diagram.data();
}

QToolButton*
KnobGuiLensDiagram::getCollapseButton() const
{
    return _collapse.data();
}

QCheckBox*
KnobGuiLensDiagram::getMeridianToggle() const
{
    return _meridianToggle.data();
}

bool
KnobGuiLensDiagram::isDataValid() const
{
    return _valid;
}

bool
KnobGuiLensDiagram::isComputing() const
{
    return _refreshPosted || _running || _queued.has_value();
}

bool
KnobGuiLensDiagram::isExpanded() const
{
    return _expanded;
}

LensDiagramInputs
KnobGuiLensDiagram::inputsFromData(const Optics::LensDiagramData& data,
                                   Optics::Meridian meridian)
{
    LensDiagramInputs inputs;

    if (!data.valid) {
        return inputs;
    }
    inputs.system = data.system;
    inputs.stopSemiDiameter = data.stopSemiDiameter;
    inputs.imagePlaneZ = data.imagePlaneZ;
    inputs.fieldHeights.push_back(0.);
    if (data.cornerHeight > 0.) {
        inputs.fieldHeights.push_back(data.cornerHeight);
    }
    inputs.cornerHeight = data.cornerHeight;
    inputs.pupilTerms = data.pupilTerms;
    inputs.meridian = data.anamorphic ? meridian : Optics::Meridian::YZ;
    inputs.rayStyle = LensDiagramInputs::eRayStyleBlocked;

    return inputs;
}

void
KnobGuiLensDiagram::createWidget(QHBoxLayout* layout)
{
    QWidget* parent = layout->parentWidget();
    KnobLensDiagramPtr knob = _knob.lock();
    const QString name = QString::fromUtf8(knob ? knob->getName().c_str() : "");

    _header = new QWidget(parent);
    _header->setObjectName(QString::fromUtf8("LensDiagramHeader_") + name);
    QHBoxLayout* headerLayout = new QHBoxLayout(_header);
    headerLayout->setContentsMargins(0, 0, 0, 0);
    headerLayout->setSpacing(TO_DPIX(8));

    _collapse = new QToolButton(_header);
    _collapse->setObjectName(QString::fromUtf8("LensDiagramCollapse"));
    _collapse->setText(QString::fromUtf8(knob ? knob->getLabel().c_str() : ""));
    _collapse->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    _collapse->setArrowType(_expanded ? Qt::DownArrow : Qt::RightArrow);
    _collapse->setAutoRaise(true);
    _collapse->setFocusPolicy(Qt::NoFocus);
    _collapse->setToolTip(toolTip());
    QObject::connect(_collapse.data(), &QToolButton::clicked, this, [this]() {
        setExpanded(!_expanded);
    });
    headerLayout->addWidget(_collapse);
    headerLayout->addStretch(1);

    _meridianToggle = new QCheckBox(tr("X-Z Plane"), _header);
    _meridianToggle->setObjectName(QString::fromUtf8("LensDiagramMeridian"));
    _meridianToggle->setFocusPolicy(Qt::NoFocus);
    _meridianToggle->setToolTip(tr("Draws the anamorphic lens in the x-z plane, across its squeeze, "
                                   "instead of the y-z plane."));
    QObject::connect(_meridianToggle.data(), &QCheckBox::toggled, this, [this](bool) {
        refresh();
    });
    headerLayout->addWidget(_meridianToggle);
    layout->addWidget(_header, 1);

    _diagram = new LensDiagramWidget(parent);
    _diagram->setObjectName(QString::fromUtf8("LensDiagram_") + name);
    // The widget's own minimum is sized for a dialog; a properties panel needs it narrower.
    _diagram->setMinimumSize(TO_DPIX(200), TO_DPIY(kDiagramHeight));
    _diagram->setFixedHeight(TO_DPIY(kDiagramHeight));
    _diagram->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

    // The page showing again, after another tab or a closed panel, brings a stale diagram up to date.
    if (parent) {
        parent->installEventFilter(this);
    }

    stopListening();
    if (knob) {
        // knobChanged, which requests the refresh, can run off the main thread.
        _listener = knob->addRefreshListener([this]() {
            postRefresh();
        });
    }
    KnobHolder* holder = knob ? knob->getHolder() : nullptr;
    AppInstancePtr app = holder ? holder->getApp() : AppInstancePtr();
    TimeLinePtr timeline = app ? app->getTimeLine() : TimeLinePtr();
    if (timeline) {
        // Animated parameters give a different lens at each frame.
        QObject::connect(timeline.get(), &TimeLine::frameChanged, this, [this](SequenceTime, int) {
            postRefresh();
        });
    }
    postRefresh();
}

bool
KnobGuiLensDiagram::eventFilter(QObject* watched,
                                QEvent* event)
{
    if (_stale && (event->type() == QEvent::Show)) {
        postRefresh();
    }

    return KnobGui::eventFilter(watched, event);
}

void
KnobGuiLensDiagram::postRefresh()
{
    if (_refreshPosted.exchange(true)) {
        return;
    }
    QMetaObject::invokeMethod(this, [this]() {
        _refreshPosted = false;
        refresh(); }, Qt::QueuedConnection);
}

void
KnobGuiLensDiagram::stopListening()
{
    if (_listener < 0) {
        return;
    }
    if (KnobLensDiagramPtr knob = _knob.lock()) {
        knob->removeRefreshListener(_listener);
    }
    _listener = -1;
}

void
KnobGuiLensDiagram::removeSpecificGui()
{
    stopListening();
    ++_generation;
    _queued.reset();
    if (_header) {
        _header->deleteLater();
    }
    if (_diagram) {
        _diagram->deleteLater();
    }
}

void
KnobGuiLensDiagram::_hide()
{
    _hiddenByHolder = true;
    applyVisibility();
}

void
KnobGuiLensDiagram::_show()
{
    _hiddenByHolder = false;
    applyVisibility();
    if (_stale) {
        postRefresh();
    }
}

void
KnobGuiLensDiagram::applyVisibility()
{
    const bool showHeader = _valid && !_hiddenByHolder;

    if (_header) {
        if (showHeader) {
            KnobGui::showWidget(_header);
        } else {
            _header->hide();
        }
    }
    if (_meridianToggle) {
        _meridianToggle->setVisible(_anamorphic);
    }
    if (_diagram) {
        if (showHeader && _expanded) {
            KnobGui::showWidget(_diagram);
        } else {
            _diagram->hide();
        }
    }
}

void
KnobGuiLensDiagram::setExpanded(bool expanded)
{
    _expanded = expanded;
    if (_collapse) {
        _collapse->setArrowType(_expanded ? Qt::DownArrow : Qt::RightArrow);
    }
    applyVisibility();
    if (_expanded && _stale) {
        refresh();
    }
}

bool
KnobGuiLensDiagram::isOnScreen() const
{
    const QWidget* row = _header ? _header->parentWidget() : nullptr;

    return !_hiddenByHolder && row && row->isVisible();
}

void
KnobGuiLensDiagram::refresh()
{
    KnobLensDiagramPtr knob = _knob.lock();

    if (!knob) {
        return;
    }
    const bool trace = _expanded && _diagram;
    if (!isOnScreen() || (!trace && _valid)) {
        // A read already running is for older data, and must not clear the mark.
        ++_generation;
        _queued.reset();
        _stale = true;

        return;
    }
    Request request;
    request.time = knob->getCurrentTime();
    request.meridian = (_meridianToggle && _meridianToggle->isChecked()) ? Optics::Meridian::XZ : Optics::Meridian::YZ;
    request.trace = trace;
    ++_generation;
    if (_running) {
        _queued = request;

        return;
    }
    startJob(request);
}

void
KnobGuiLensDiagram::startJob(const Request& request)
{
    KnobLensDiagramPtr knob = _knob.lock();

    if (!knob) {
        return;
    }
    _running = true;
    _runningGeneration = _generation;
    const KnobLensDiagram::DataSourcePtr source = knob->getDataSource();
    _watcher->setFuture(QtConcurrent::run([source, request]() {
        Result result;
        const Optics::LensDiagramData data = source->read(request.time);
        result.valid = data.valid && data.system;
        result.anamorphic = result.valid && data.anamorphic;
        if (result.valid && request.trace) {
            result.geometry = computeLensDiagram(inputsFromData(data, request.meridian));
        }

        return result;
    }));
}

void
KnobGuiLensDiagram::onJobFinished()
{
    if (!_running) {
        return;
    }
    _running = false;
    if (_queued) {
        const Request next = *_queued;
        _queued.reset();
        startJob(next);

        return;
    }
    if (_runningGeneration != _generation) {
        return;
    }
    const QFuture<Result> future = _watcher->future();
    if (!future.resultCount()) {
        return;
    }
    const Result result = future.result();
    _valid = result.valid;
    _anamorphic = result.anamorphic;
    if (!_valid) {
        _stale = false;
        if (_diagram) {
            _diagram->clear();
        }
    } else if (result.geometry && _diagram) {
        _stale = false;
        _diagram->setDiagram(*result.geometry);
    } else {
        _stale = true;
    }
    applyVisibility();
}

NATRON_NAMESPACE_EXIT
