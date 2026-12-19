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

#include "PhotoExportDialog.h"

#include <algorithm>
#include <atomic>
#include <climits>
#include <deque>
#include <list>
#include <memory>

#include <QtConcurrent/QtConcurrentRun>
#include <QtCore/QDate>
#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <QtCore/QFutureWatcher>
#include <QtCore/QSet>
#include <QtCore/QSettings>
#include <QtCore/QSignalBlocker>
#include <QtCore/QStringList>
#include <QtCore/QThreadPool>
#include <QtCore/QTimer>
#include <QtCore/QVariant>
#include <QtWidgets/QCheckBox>
#include <QtWidgets/QComboBox>
#include <QtWidgets/QDialogButtonBox>
#include <QtWidgets/QFileDialog>
#include <QtWidgets/QFormLayout>
#include <QtWidgets/QHBoxLayout>
#include <QtWidgets/QInputDialog>
#include <QtWidgets/QLabel>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QListWidget>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QSpinBox>
#include <QtWidgets/QToolButton>
#include <QtWidgets/QVBoxLayout>

#include "Engine/AppManager.h"
#include "Engine/Node.h"
#include "Engine/Nodes/IO/RenderOutput.h"
#include "Engine/OutputEffectInstance.h"
#include "Engine/ProcessHandler.h"
#include "Engine/ProjectColorManagement.h"
#include "Engine/Settings.h"
#include "Engine/ViewerInstance.h"
#include "Gui/Gui.h"
#include "Gui/GuiAppInstance.h"
#include "Gui/ProgressPanel.h"

NATRON_NAMESPACE_ENTER

namespace {
const char kLastPresetKey[] = "PhotoLibrary/exportPreset";
constexpr int kReplanDelayMs = 300;

QString
fromStd(const std::string& s)
{
    return QString::fromStdString(s);
}

constexpr int kColourMatchViewerIndex = 0;
constexpr int kColourFromOutputIndex = 1;

void
selectData(QComboBox* combo, const QString& data)
{
    int index = combo->findData(data);
    if (index < 0) {
        combo->addItem(data, data);
        index = combo->count() - 1;
    }
    combo->setCurrentIndex(index);
}
} // namespace

// ---------------------------------------------------------------------------------------------
// The dialog

struct PhotoExportDialog::Implementation {
    PhotoExportDialog* q;
    std::vector<PhotoExportItem> items;
    std::vector<PhotoExportPreset> presets;
    QComboBox* presetCombo = nullptr;
    QPushButton* saveAs = nullptr;
    QPushButton* remove = nullptr;
    QLineEdit* purposes = nullptr;
    QComboBox* fileType = nullptr;
    QComboBox* resize = nullptr;
    QSpinBox* resizeValue = nullptr;
    QComboBox* colourspace = nullptr; ///< Match the viewer, From the output, then the config's spaces
    QCheckBox* viewForSceneReferred = nullptr;
    QComboBox* bitDepth = nullptr;
    QSpinBox* quality = nullptr;
    QLineEdit* folder = nullptr;
    QLineEdit* fileName = nullptr;
    QComboBox* conflict = nullptr;
    QLabel* summary = nullptr;
    QPushButton* exportButton = nullptr;
    QTimer* replanTimer = nullptr;
    QTimer* describeTimer = nullptr;
    std::string templatePath;
    std::string date;
    // Projects can only be loaded on the main thread, so each item is read once, one per event
    // loop turn, and every edit only replans from what was read, on planPool.
    std::vector<PhotoExportItemOutputs> describing;
    std::shared_ptr<const std::vector<PhotoExportItemOutputs>> described;
    QThreadPool planPool;
    QFutureWatcher<PhotoExportPlan> planWatcher;
    std::shared_ptr<std::atomic<bool>> planCancel;
    bool planQueued = false;
    std::unique_ptr<PhotoExportPlan> plan;

    explicit Implementation(PhotoExportDialog* owner)
        : q(owner)
    {
        planPool.setMaxThreadCount(1);
    }

    void showPreset(const PhotoExportPreset& p);
    PhotoExportPreset edited() const;
    void fillPresetCombo(const QString& select);
    void saveAsNew();
    void removePreset();
    void invalidate();
    void describeNext();
    void replan();
    void planFinished();
    void cancelPlan();
    void showSummary();
    void reportBackup(const std::string& backup, const QString& title);
};

void
PhotoExportDialog::Implementation::fillPresetCombo(const QString& select)
{
    QSignalBlocker block(presetCombo);
    presetCombo->clear();
    for (const PhotoExportPreset& p : presets) {
        presetCombo->addItem(fromStd(p.name));
    }
    const int index = presetCombo->findText(select);
    presetCombo->setCurrentIndex(index < 0 ? 0 : index);
}

void
PhotoExportDialog::Implementation::showPreset(const PhotoExportPreset& p)
{
    const QSignalBlocker b1(purposes), b2(fileType), b3(resize), b4(resizeValue), b5(colourspace), b6(bitDepth), b7(quality), b8(folder),
        b9(fileName), b10(conflict), b11(viewForSceneReferred);
    QStringList list;
    for (const std::string& purpose : p.purposes) {
        list << fromStd(purpose);
    }
    purposes->setText(list.join(QStringLiteral(", ")));
    selectData(fileType, fromStd(p.fileType));
    selectData(resize, fromStd(p.resize));
    resizeValue->setValue(p.resizeValue);
    if (!p.colourspace.empty()) {
        selectData(colourspace, fromStd(p.colourspace));
    } else {
        colourspace->setCurrentIndex(p.matchViewer ? kColourMatchViewerIndex : kColourFromOutputIndex);
    }
    viewForSceneReferred->setChecked(p.viewForSceneReferred);
    viewForSceneReferred->setEnabled(colourspace->currentIndex() == kColourMatchViewerIndex);
    selectData(bitDepth, fromStd(p.bitDepth));
    quality->setValue(p.quality);
    folder->setText(fromStd(p.folderTemplate));
    fileName->setText(fromStd(p.fileNameTemplate));
    conflict->setCurrentIndex(conflict->findData(static_cast<int>(p.conflict)));
    remove->setEnabled(!p.builtIn);
}

PhotoExportPreset
PhotoExportDialog::Implementation::edited() const
{
    PhotoExportPreset p;
    const int index = presetCombo->currentIndex();
    if ((index >= 0) && (index < static_cast<int>(presets.size()))) {
        p.name = presets[index].name;
    }
    for (const QString& purpose : purposes->text().split(QLatin1Char(','), Qt::SkipEmptyParts)) {
        const QString trimmed = purpose.trimmed();
        if (!trimmed.isEmpty()) {
            p.purposes.push_back(trimmed.toStdString());
        }
    }
    p.fileType = fileType->currentData().toString().toStdString();
    p.resize = resize->currentData().toString().toStdString();
    p.resizeValue = resizeValue->value();
    const int colourIndex = colourspace->currentIndex();
    p.matchViewer = colourIndex == kColourMatchViewerIndex;
    p.colourspace = (colourIndex > kColourFromOutputIndex) ? colourspace->currentData().toString().toStdString() : std::string();
    p.viewForSceneReferred = viewForSceneReferred->isChecked();
    p.bitDepth = bitDepth->currentData().toString().toStdString();
    p.quality = quality->value();
    p.folderTemplate = folder->text().trimmed().toStdString();
    p.fileNameTemplate = fileName->text().trimmed().toStdString();
    p.conflict = static_cast<PhotoExportPreset::ConflictPolicy>(conflict->currentData().toInt());

    return p;
}

void
PhotoExportDialog::Implementation::saveAsNew()
{
    bool ok = false;
    const QString current = presetCombo->currentText();
    const QString name = QInputDialog::getText(q, tr("Save Preset"), tr("Preset name:"), QLineEdit::Normal,
                                               current.isEmpty() ? QString() : tr("%1 copy").arg(current), &ok)
                             .trimmed();
    if (!ok || name.isEmpty()) {
        return;
    }
    PhotoExportPreset p = edited();
    p.name = name.toStdString();
    p.builtIn = false;
    bool replaced = false;
    for (PhotoExportPreset& existing : presets) {
        if (existing.name == p.name) {
            existing = p;
            replaced = true;
        }
    }
    if (!replaced) {
        presets.push_back(p);
    }
    std::string backup;
    const std::string error = saveExportPresets(exportPresetsFile(), presets, &backup);
    if (!error.empty()) {
        QMessageBox::warning(q, tr("Save Preset"), fromStd(error));

        return;
    }
    reportBackup(backup, tr("Save Preset"));
    fillPresetCombo(name);
    showPreset(p);
    QSettings().setValue(QString::fromUtf8(kLastPresetKey), name);
}

void
PhotoExportDialog::Implementation::removePreset()
{
    const int index = presetCombo->currentIndex();
    if ((index < 0) || (index >= static_cast<int>(presets.size())) || presets[index].builtIn) {
        return;
    }
    presets.erase(presets.begin() + index);
    std::string backup;
    std::string error = saveExportPresets(exportPresetsFile(), presets, &backup);
    if (error.empty()) {
        reportBackup(backup, tr("Delete Preset"));
        // Brings back a built-in the deleted preset was stored over.
        error = loadExportPresets(exportPresetsFile(), &presets);
    }
    if (!error.empty()) {
        QMessageBox::warning(q, tr("Delete Preset"), fromStd(error));
    }
    fillPresetCombo(QString());
    showPreset(presets.empty() ? PhotoExportPreset() : presets[presetCombo->currentIndex()]);
    invalidate();
}

void
PhotoExportDialog::Implementation::reportBackup(const std::string& backup, const QString& title)
{
    if (!backup.empty()) {
        QMessageBox::information(q, title, tr("The export presets file could not be read completely, so it was kept as %1 before being replaced.").arg(fromStd(backup)));
    }
}

void
PhotoExportDialog::Implementation::invalidate()
{
    cancelPlan();
    plan.reset();
    showSummary();
    replanTimer->start();
}

void
PhotoExportDialog::Implementation::cancelPlan()
{
    if (planCancel) {
        planCancel->store(true);
    }
}

void
PhotoExportDialog::Implementation::describeNext()
{
    if (describing.size() < items.size()) {
        describing.push_back(describeExportItem(items[describing.size()], templatePath));
        showSummary();
        describeTimer->start();

        return;
    }
    described = std::make_shared<const std::vector<PhotoExportItemOutputs>>(std::move(describing));
    describing.clear();
    replan();
}

void
PhotoExportDialog::Implementation::replan()
{
    replanTimer->stop();
    if (!described) {
        return;
    }
    if (planWatcher.isRunning()) {
        cancelPlan();
        planQueued = true;

        return;
    }
    planQueued = false;
    plan.reset();
    planCancel = std::make_shared<std::atomic<bool>>(false);
    const std::shared_ptr<std::atomic<bool>> cancel = planCancel;
    const std::shared_ptr<const std::vector<PhotoExportItemOutputs>> outputs = described;
    const std::vector<PhotoExportItem> planItems = items;
    const PhotoExportPreset preset = edited();
    const std::string planDate = date;
    planWatcher.setFuture(QtConcurrent::run(&planPool, [planItems, outputs, preset, planDate, cancel]() {
        return planExport(planItems, *outputs, preset, planDate, *cancel);
    }));
    showSummary();
}

void
PhotoExportDialog::Implementation::planFinished()
{
    const PhotoExportPlan result = planWatcher.result();
    if (planQueued || result.cancelled || planCancel->load()) {
        if (planQueued) {
            replan();
        }

        return;
    }
    plan.reset(new PhotoExportPlan(result));
    showSummary();
}

void
PhotoExportDialog::Implementation::showSummary()
{
    const int images = static_cast<int>(items.size());
    const bool planned = static_cast<bool>(plan);
    const int files = planned ? static_cast<int>(plan->files.size()) : 0;
    QString text;
    if (!described) {
        text = tr("Reading the images to export: %1 of %2.").arg(static_cast<int>(describing.size())).arg(images);
    } else if (!planned) {
        text = tr("Counting the files to write...");
    } else {
        text = tr("%n file(s) will be written", nullptr, files) + tr(" for %n image(s).", nullptr, images);
        if (plan->kept > 0) {
            text += QLatin1Char(' ') + tr("%n existing file(s) will be kept.", nullptr, plan->kept);
        }
        const int problems = static_cast<int>(plan->problems.size());
        if (problems > 0) {
            text += QLatin1Char(' ') + tr("%n image(s) have nothing to export or cannot be exported.", nullptr, problems);
        }
    }
    summary->setText(text);
    q->setProperty("natronPhotoExportPlannedFiles", files);
    q->setProperty("natronPhotoExportPlanned", planned);
}

PhotoExportDialog::PhotoExportDialog(const std::vector<PhotoExportItem>& items, const std::vector<std::string>& skipped, QWidget* parent)
    : QDialog(parent)
    , _imp(new Implementation(this))
{
    _imp->items = items;
    setObjectName(QStringLiteral("PhotoExportDialog"));
    setWindowTitle(tr("Export"));
    QVBoxLayout* layout = new QVBoxLayout(this);
    QLabel* intro = new QLabel(tr("Export the latest take of %n image(s). Images without a take render through the photo default template.", nullptr,
                                  static_cast<int>(items.size())),
                               this);
    intro->setWordWrap(true);
    layout->addWidget(intro);

    QHBoxLayout* presetRow = new QHBoxLayout();
    presetRow->addWidget(new QLabel(tr("Preset"), this));
    _imp->presetCombo = new QComboBox(this);
    _imp->presetCombo->setObjectName(QStringLiteral("photoExportPreset"));
    presetRow->addWidget(_imp->presetCombo, 1);
    _imp->saveAs = new QPushButton(tr("Save as New Preset..."), this);
    _imp->saveAs->setObjectName(QStringLiteral("photoExportSaveAs"));
    _imp->saveAs->setToolTip(tr("Stores the settings below as a preset of their own."));
    presetRow->addWidget(_imp->saveAs);
    _imp->remove = new QPushButton(tr("Delete Preset"), this);
    _imp->remove->setObjectName(QStringLiteral("photoExportDelete"));
    presetRow->addWidget(_imp->remove);
    layout->addLayout(presetRow);

    const QString fromOutput = tr("From the output");
    QFormLayout* form = new QFormLayout();
    _imp->purposes = new QLineEdit(this);
    _imp->purposes->setObjectName(QStringLiteral("photoExportPurposes"));
    _imp->purposes->setPlaceholderText(tr("All purposes"));
    _imp->purposes->setToolTip(tr("The RenderOutput purposes to export, separated by commas. Empty exports every purpose but thumbnail."));
    form->addRow(tr("Purposes"), _imp->purposes);

    _imp->fileType = new QComboBox(this);
    _imp->fileType->setObjectName(QStringLiteral("photoExportFileType"));
    _imp->fileType->addItem(fromOutput, QString());
    for (const std::string& type : exportFileTypes()) {
        _imp->fileType->addItem(fromStd(type), fromStd(type));
    }
    form->addRow(tr("File Type"), _imp->fileType);

    QHBoxLayout* resizeRow = new QHBoxLayout();
    _imp->resize = new QComboBox(this);
    _imp->resize->setObjectName(QStringLiteral("photoExportResize"));
    _imp->resize->addItem(fromOutput, QString());
    _imp->resize->addItem(tr("None"), QString::fromUtf8(kRenderOutputResizeNone));
    _imp->resize->addItem(tr("Long Edge"), QString::fromUtf8(kRenderOutputResizeLongEdge));
    _imp->resize->addItem(tr("Short Edge"), QString::fromUtf8(kRenderOutputResizeShortEdge));
    _imp->resize->addItem(tr("Width"), QString::fromUtf8(kRenderOutputResizeWidth));
    _imp->resize->addItem(tr("Height"), QString::fromUtf8(kRenderOutputResizeHeight));
    _imp->resize->addItem(tr("Percent"), QString::fromUtf8(kRenderOutputResizePercent));
    _imp->resizeValue = new QSpinBox(this);
    _imp->resizeValue->setObjectName(QStringLiteral("photoExportResizeValue"));
    _imp->resizeValue->setRange(0, INT_MAX);
    _imp->resizeValue->setSpecialValueText(fromOutput);
    _imp->resizeValue->setToolTip(tr("Pixels, or percent for Percent."));
    resizeRow->addWidget(_imp->resize, 1);
    resizeRow->addWidget(_imp->resizeValue);
    form->addRow(tr("Resize"), resizeRow);

    _imp->colourspace = new QComboBox(this);
    _imp->colourspace->setObjectName(QStringLiteral("photoExportColourspace"));
    _imp->colourspace->addItem(tr("Match the Viewer"));
    _imp->colourspace->addItem(fromOutput, QString());
    {
        ProjectColorManagement colours;
        std::string colourError;
        const std::string envOverride = appPTR->getCurrentSettings()->getOCIOEnvOverride();
        colours.load(envOverride.empty() ? appPTR->getCurrentSettings()->getDefaultOCIOConfigSourceForNewProjects() : envOverride, std::string(), &colourError);
        for (const std::string& space : colours.getColorSpaces()) {
            _imp->colourspace->addItem(fromStd(space), fromStd(space));
        }
    }
    _imp->colourspace->setToolTip(tr("The colourspace the files are written in. Match the Viewer writes JPEG, PNG, "
                                     "integer TIFF and other display-referred files through the display and view the "
                                     "active viewer shows, so they look as the viewer shows them; EXR and other float "
                                     "or log files keep their output's colourspace unless Bake the View into EXR is on. "
                                     "From the output uses each output's own colourspace."));
    form->addRow(tr("Colourspace"), _imp->colourspace);

    _imp->viewForSceneReferred = new QCheckBox(tr("Bake the View into EXR"), this);
    _imp->viewForSceneReferred->setObjectName(QStringLiteral("photoExportViewForSceneReferred"));
    _imp->viewForSceneReferred->setToolTip(tr("Also write EXR and other float or log files through the viewer's display "
                                              "and view, instead of keeping them scene-linear."));
    form->addRow(QString(), _imp->viewForSceneReferred);

    _imp->bitDepth = new QComboBox(this);
    _imp->bitDepth->setObjectName(QStringLiteral("photoExportBitDepth"));
    _imp->bitDepth->addItem(fromOutput, QString());
    for (const std::string& depth : exportBitDepths()) {
        _imp->bitDepth->addItem(fromStd(depth), fromStd(depth));
    }
    form->addRow(tr("Bit Depth"), _imp->bitDepth);

    _imp->quality = new QSpinBox(this);
    _imp->quality->setObjectName(QStringLiteral("photoExportQuality"));
    _imp->quality->setRange(0, 100);
    _imp->quality->setSpecialValueText(fromOutput);
    form->addRow(tr("Quality"), _imp->quality);

    QHBoxLayout* folderRow = new QHBoxLayout();
    _imp->folder = new QLineEdit(this);
    _imp->folder->setObjectName(QStringLiteral("photoExportFolder"));
    _imp->folder->setPlaceholderText(tr("The image's folder"));
    _imp->folder->setToolTip(tr("The folder the files go to. A relative folder is relative to the image's folder. "
                                "Subfolders that vary per image go in the File Name."));
    QToolButton* browse = new QToolButton(this);
    browse->setObjectName(QStringLiteral("photoExportBrowse"));
    browse->setText(QStringLiteral("..."));
    folderRow->addWidget(_imp->folder, 1);
    folderRow->addWidget(browse);
    form->addRow(tr("Folder"), folderRow);

    _imp->fileName = new QLineEdit(this);
    _imp->fileName->setObjectName(QStringLiteral("photoExportFileName"));
    _imp->fileName->setPlaceholderText(fromOutput);
    _imp->fileName->setToolTip(tr("The file name without extension, using {stem}, {ext}, {purpose}, {take}, {version} and {date}. "
                                  "Subfolders can come first, separated by '/' and using {purpose}, {stem}, {take} and {date}; they are created in the folder."));
    form->addRow(tr("File Name"), _imp->fileName);

    _imp->conflict = new QComboBox(this);
    _imp->conflict->setObjectName(QStringLiteral("photoExportConflict"));
    _imp->conflict->addItem(tr("Write under a new name"), static_cast<int>(PhotoExportPreset::eConflictUniqueName));
    _imp->conflict->addItem(tr("Keep the existing file"), static_cast<int>(PhotoExportPreset::eConflictSkip));
    _imp->conflict->addItem(tr("Overwrite"), static_cast<int>(PhotoExportPreset::eConflictOverwrite));
    form->addRow(tr("If a File Exists"), _imp->conflict);
    layout->addLayout(form);

    _imp->summary = new QLabel(this);
    _imp->summary->setObjectName(QStringLiteral("photoExportSummary"));
    _imp->summary->setWordWrap(true);
    layout->addWidget(_imp->summary);

    if (!skipped.empty()) {
        layout->addWidget(new QLabel(tr("Not exported:"), this));
        QListWidget* list = new QListWidget(this);
        list->setObjectName(QStringLiteral("photoExportSkipped"));
        list->setMaximumHeight(100);
        for (const std::string& line : skipped) {
            list->addItem(fromStd(line));
        }
        layout->addWidget(list);
    }

    QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    _imp->exportButton = buttons->button(QDialogButtonBox::Ok);
    _imp->exportButton->setText(tr("Export"));
    _imp->exportButton->setObjectName(QStringLiteral("photoExportStart"));
    _imp->exportButton->setEnabled(!items.empty());
    layout->addWidget(buttons);
    resize(560, sizeHint().height());

    std::string error = loadExportPresets(exportPresetsFile(), &_imp->presets);
    if (!error.empty()) {
        QTimer::singleShot(0, this, [this, error]() { QMessageBox::warning(this, tr("Export Presets"), fromStd(error)); });
    }
    _imp->fillPresetCombo(QSettings().value(QString::fromUtf8(kLastPresetKey)).toString());
    _imp->showPreset(_imp->presets[_imp->presetCombo->currentIndex()]);

    _imp->templatePath = appPTR->getCurrentSettings()->getPhotoDefaultTemplate();
    _imp->date = QDate::currentDate().toString(QStringLiteral("yyyyMMdd")).toStdString();
    _imp->replanTimer = new QTimer(this);
    _imp->replanTimer->setSingleShot(true);
    _imp->replanTimer->setInterval(kReplanDelayMs);
    QObject::connect(_imp->replanTimer, &QTimer::timeout, this, [this]() { _imp->replan(); });
    _imp->describeTimer = new QTimer(this);
    _imp->describeTimer->setSingleShot(true);
    _imp->describeTimer->setInterval(0);
    QObject::connect(_imp->describeTimer, &QTimer::timeout, this, [this]() { _imp->describeNext(); });
    QObject::connect(&_imp->planWatcher, &QFutureWatcher<PhotoExportPlan>::finished, this, [this]() { _imp->planFinished(); });
    auto changed = [this]() { _imp->invalidate(); };
    QObject::connect(_imp->presetCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this, changed](int index) {
        if ((index >= 0) && (index < static_cast<int>(_imp->presets.size()))) {
            _imp->showPreset(_imp->presets[index]);
        }
        changed();
    });
    for (QLineEdit* edit : { _imp->purposes, _imp->folder, _imp->fileName }) {
        QObject::connect(edit, &QLineEdit::textChanged, this, changed);
    }
    for (QComboBox* combo : { _imp->fileType, _imp->resize, _imp->colourspace, _imp->bitDepth, _imp->conflict }) {
        QObject::connect(combo, qOverload<int>(&QComboBox::currentIndexChanged), this, changed);
    }
    for (QSpinBox* spin : { _imp->resizeValue, _imp->quality }) {
        QObject::connect(spin, qOverload<int>(&QSpinBox::valueChanged), this, changed);
    }
    QObject::connect(_imp->viewForSceneReferred, &QCheckBox::toggled, this, changed);
    QObject::connect(_imp->colourspace, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int index) {
        _imp->viewForSceneReferred->setEnabled(index == kColourMatchViewerIndex);
    });
    QObject::connect(_imp->saveAs, &QPushButton::clicked, this, [this]() { _imp->saveAsNew(); });
    QObject::connect(_imp->remove, &QPushButton::clicked, this, [this]() { _imp->removePreset(); });
    QObject::connect(browse, &QToolButton::clicked, this, [this]() {
        QString start = _imp->folder->text().trimmed();
        if (start.startsWith(QStringLiteral("~/"))) {
            start = QDir::homePath() + start.mid(1);
        }
        while (!start.isEmpty() && !QFileInfo(start).isDir()) {
            const QString parent = QFileInfo(start).absolutePath();
            start = (parent == start) ? QString() : parent;
        }
        const QString dir = QFileDialog::getExistingDirectory(this, tr("Export Folder"), start.isEmpty() ? QDir::homePath() : start);
        if (!dir.isEmpty()) {
            _imp->folder->setText(dir);
        }
    });
    QObject::connect(buttons, &QDialogButtonBox::accepted, this, [this]() {
        QSettings().setValue(QString::fromUtf8(kLastPresetKey), _imp->presetCombo->currentText());
        _imp->describeTimer->stop();
        _imp->replanTimer->stop();
        _imp->cancelPlan();
        accept();
    });
    QObject::connect(buttons, &QDialogButtonBox::rejected, this, [this]() {
        _imp->describeTimer->stop();
        _imp->replanTimer->stop();
        _imp->cancelPlan();
        reject();
    });
    _imp->showSummary();
    _imp->describeTimer->start();
}

PhotoExportDialog::~PhotoExportDialog()
{
    _imp->describeTimer->stop();
    _imp->replanTimer->stop();
    _imp->cancelPlan();
    _imp->planWatcher.disconnect();
    _imp->planPool.waitForDone();
}

PhotoExportPreset
PhotoExportDialog::preset() const
{
    return _imp->edited();
}

// ---------------------------------------------------------------------------------------------
// The queue

namespace {
struct PendingExport {
    std::vector<PhotoExportItem> items;
    PhotoExportPreset preset;
    std::vector<std::string> skipped;
    std::string display;
    std::string view;
    std::string look;
};
} // namespace

struct PhotoExportQueue::Implementation {
    PhotoExportQueue* q;
    Gui* gui = nullptr;
    std::deque<PendingExport> waiting;
    std::unique_ptr<PhotoExportJob> job;
    QString presetName;
    QString lastResult;
    QStringList files;
    QStringList errors;
    int exportsFinished = 0;
    QLabel* status = nullptr;
    QPushButton* clear = nullptr;
    QListWidget* errorList = nullptr;

    explicit Implementation(PhotoExportQueue* owner)
        : q(owner)
    {
    }

    void startNext();
    void finishJob();
    void refresh();
    void showRender(OutputEffectInstance* writer, int frame, const ProcessHandlerPtr& process, const QString& file);
};

void
PhotoExportQueue::Implementation::showRender(OutputEffectInstance* writer,
                                             int frame,
                                             const ProcessHandlerPtr& process,
                                             const QString& file)
{
    ProgressPanel* panel = gui ? gui->getProgressPanel() : nullptr;
    NodePtr node = writer ? writer->getNode() : NodePtr();
    if (!panel || !node || !process) {
        return;
    }
    panel->startTask(node, frame, frame, 1, false, true, tr("Export %1").arg(QFileInfo(file).fileName()), process);
}

void
PhotoExportQueue::Implementation::startNext()
{
    if (job || waiting.empty()) {
        return;
    }
    PendingExport next = waiting.front();
    waiting.pop_front();
    for (const std::string& line : next.skipped) {
        errors << fromStd(line);
    }
    presetName = fromStd(next.preset.name);
    job.reset(new PhotoExportJob(next.items, next.preset));
    job->setViewerTransform(next.display, next.view, next.look);
    QObject::connect(job.get(), &PhotoExportJob::itemChanged, q, [this]() { refresh(); });
    QObject::connect(job.get(), &PhotoExportJob::outputRenderStarted, q,
                     [this](int, OutputEffectInstance* writer, int frame, const ProcessHandlerPtr& process, const QString& file) {
                         showRender(writer, frame, process, file);
                     });
    // The job is still inside its own call when it says it finished.
    QObject::connect(job.get(), &PhotoExportJob::finished, q, [this]() { finishJob(); }, Qt::QueuedConnection);
    job->start();
    Q_EMIT q->runningChanged(true);
    refresh();
}

void
PhotoExportQueue::Implementation::finishJob()
{
    if (!job) {
        return;
    }
    for (const std::string& file : job->files()) {
        files << fromStd(file);
    }
    for (const std::string& line : job->errors()) {
        errors << fromStd(line);
    }
    int done = 0;
    for (int i = 0; i < job->itemCount(); ++i) {
        if (job->item(i).state == PhotoExportJob::eItemDone) {
            ++done;
        }
    }
    const int written = static_cast<int>(job->files().size());
    lastResult = job->isCancelled() ? tr("Export cancelled: %n file(s) written", nullptr, written)
                                    : tr("Exported %n image(s)", nullptr, done) + tr(", %n file(s) written", nullptr, written);
    QSet<QString> folders;
    for (const std::string& file : job->files()) {
        folders.insert(QFileInfo(fromStd(file)).absolutePath());
    }
    if (folders.size() == 1) {
        lastResult += tr(" to %1").arg(*folders.begin());
    } else if (folders.size() > 1) {
        lastResult += tr(" to %n folder(s)", nullptr, static_cast<int>(folders.size()));
    }
    if (!presetName.isEmpty()) {
        lastResult += tr(" with %1").arg(presetName);
    }
    job.reset();
    ++exportsFinished;
    startNext();
    if (!job) {
        Q_EMIT q->runningChanged(false);
    }
    refresh();
}

void
PhotoExportQueue::Implementation::refresh()
{
    const bool running = job != nullptr;
    if (running) {
        const int count = job->itemCount();
        QString text = job->isCancelled() ? tr("Cancelling the export with %1").arg(presetName)
                                          : tr("Exporting with %1: %2 of %3 images").arg(presetName).arg(job->itemsDone()).arg(count);
        if (!waiting.empty()) {
            text += tr(", %n more export(s) waiting", nullptr, static_cast<int>(waiting.size()));
        }
        status->setText(text + tr(" (see the Progress panel)"));
    } else {
        status->setText(lastResult);
    }
    clear->setVisible(!running);
    if (errorList->count() != errors.size()) {
        errorList->clear();
        errorList->addItems(errors);
        errorList->scrollToBottom();
    }
    errorList->setVisible(!errors.isEmpty());
    q->setVisible(running || !lastResult.isEmpty() || !errors.isEmpty());
    q->setProperty("natronPhotoExportRunning", running);
    q->setProperty("natronPhotoExportFinished", exportsFinished);
    q->setProperty("natronPhotoExportFiles", files);
    q->setProperty("natronPhotoExportErrors", errors);
}

PhotoExportQueue::PhotoExportQueue(Gui* gui,
                                   QWidget* parent)
    : QWidget(parent)
    , _imp(new Implementation(this))
{
    _imp->gui = gui;
    setObjectName(QStringLiteral("photoLibraryExportQueue"));
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(4, 2, 4, 2);
    QHBoxLayout* row = new QHBoxLayout();
    _imp->status = new QLabel(this);
    _imp->status->setObjectName(QStringLiteral("photoExportQueueStatus"));
    _imp->clear = new QPushButton(tr("Clear"), this);
    _imp->clear->setObjectName(QStringLiteral("photoExportQueueClear"));
    _imp->clear->setToolTip(tr("Hides the last result and empties the error list."));
    row->addWidget(_imp->status, 1);
    row->addWidget(_imp->clear);
    layout->addLayout(row);
    _imp->errorList = new QListWidget(this);
    _imp->errorList->setObjectName(QStringLiteral("photoExportQueueErrors"));
    _imp->errorList->setMaximumHeight(110);
    layout->addWidget(_imp->errorList);

    QObject::connect(_imp->clear, &QPushButton::clicked, this, [this]() {
        _imp->lastResult.clear();
        _imp->errors.clear();
        _imp->refresh();
    });
    _imp->refresh();
}

PhotoExportQueue::~PhotoExportQueue()
{
    _imp->waiting.clear();
    _imp->job.reset();
}

void
PhotoExportQueue::enqueue(const std::vector<PhotoExportItem>& items, const PhotoExportPreset& preset, const std::vector<std::string>& skipped)
{
    PendingExport pending;
    pending.items = items;
    pending.preset = preset;
    pending.skipped = skipped;
    if (preset.matchViewer && _imp->gui && _imp->gui->getApp()) {
        const GuiAppInstancePtr app = _imp->gui->getApp();
        NodePtr viewerNode = app->getActiveViewerNode();
        if (!viewerNode) {
            const std::list<NodePtr> recent = app->getViewerNodesByRecentActivity();
            if (!recent.empty()) {
                viewerNode = recent.front();
            }
        }
        const ViewerInstance* viewer = viewerNode ? dynamic_cast<const ViewerInstance*>(viewerNode->getEffectInstance().get()) : nullptr;
        if (viewer) {
            viewer->getResolvedDisplayTransform(&pending.display, &pending.view, &pending.look);
        }
    }
    _imp->waiting.push_back(pending);
    _imp->startNext();
    _imp->refresh();
}

bool
PhotoExportQueue::isRunning() const
{
    return _imp->job != nullptr;
}

void
PhotoExportQueue::cancelAll()
{
    _imp->waiting.clear();
    if (_imp->job) {
        _imp->job->cancel();
    }
    _imp->refresh();
}

NATRON_NAMESPACE_EXIT
