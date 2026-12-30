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

#include "OutputRecipeDialog.h"

#include <set>

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFont>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QSplitter>
#include <QStandardItemModel>
#include <QThreadPool>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>

NATRON_NAMESPACE_ENTER

namespace {

const int kRoleKind = Qt::UserRole;
const int kRoleIndex = Qt::UserRole + 1;
const int kKindGroup = 0;
const int kKindRecipe = 1;
const int kKindUnreadable = 2;

const char* const kKeyChoose = "choose";
const char* const kKeyBad = "bad";

QString
str(const char* text)
{
    return QString::fromLatin1(text);
}

QString
refKey(const OutputRecipe::ProfileRef& ref)
{
    switch (ref.kind) {
    case OutputRecipe::ProfileRef::eKindNone:
        return str("none");
    case OutputRecipe::ProfileRef::eKindBuiltin:
        return str("builtin:") + str(OutputRecipe::builtinId(ref.builtin));
    case OutputRecipe::ProfileRef::eKindFile:
        return str("file:") + ref.sha256 + QLatin1Char(':') + ref.name;
    case OutputRecipe::ProfileRef::eKindPicture:
        return str("picture");
    case OutputRecipe::ProfileRef::eKindProof:
        return str("proof");
    }

    return str("none");
}

bool
keyRef(const QString& key, OutputRecipe::ProfileRef* ref)
{
    if (key == str("none")) {
        *ref = OutputRecipe::ProfileRef::none();
    } else if (key == str("picture")) {
        *ref = OutputRecipe::ProfileRef::picture();
    } else if (key == str("proof")) {
        *ref = OutputRecipe::ProfileRef::sameAsProof();
    } else if (key.startsWith(str("builtin:"))) {
        IccProfile::Builtin which;
        if (!OutputRecipe::builtinFromId(key.mid(8), &which)) {
            return false;
        }
        *ref = OutputRecipe::ProfileRef::fromBuiltin(which);
    } else if (key.startsWith(str("file:"))) {
        const int colon = key.indexOf(QLatin1Char(':'), 5);
        if (colon < 0) {
            return false;
        }
        *ref = OutputRecipe::ProfileRef::fromFile(key.mid(colon + 1), key.mid(5, colon - 5));
    } else {
        return false;
    }

    return true;
}

QString
kindLabel(const IccProfile& p)
{
    switch (p.kind()) {
    case IccProfile::eKindMatrix:
        return OutputRecipeDialog::tr("matrix and curves");
    case IccProfile::eKindLut:
        return OutputRecipeDialog::tr("tables");
    case IccProfile::eKindHybrid:
        return OutputRecipeDialog::tr("tables and matrix");
    case IccProfile::eKindUnsupported:
        break;
    }

    return OutputRecipeDialog::tr("unsupported");
}

QString
classLabel(const IccProfile& p)
{
    switch (p.deviceClass()) {
    case IccProfile::eClassInput:
        return OutputRecipeDialog::tr("input");
    case IccProfile::eClassDisplay:
        return OutputRecipeDialog::tr("display");
    case IccProfile::eClassOutput:
        return OutputRecipeDialog::tr("printer");
    case IccProfile::eClassColorSpace:
        return OutputRecipeDialog::tr("colour space");
    default:
        break;
    }

    return OutputRecipeDialog::tr("other");
}

void
setComboData(QComboBox* combo, const QVariant& data)
{
    const int i = combo->findData(data);
    if (i >= 0) {
        combo->setCurrentIndex(i);
    }
}

void
disableItem(QComboBox* combo, int index, const QString& reason)
{
    QStandardItemModel* model = qobject_cast<QStandardItemModel*>(combo->model());
    if (model && model->item(index)) {
        model->item(index)->setEnabled(false);
    }
    combo->setItemData(index, reason, Qt::ToolTipRole);
}

QString
originLabel(OutputRecipeStore::Origin origin)
{
    switch (origin) {
    case OutputRecipeStore::eOriginShipped:
        return OutputRecipeDialog::tr("Shipped");
    case OutputRecipeStore::eOriginUser:
        return OutputRecipeDialog::tr("Mine");
    case OutputRecipeStore::eOriginShared:
        return OutputRecipeDialog::tr("Shared");
    }

    return QString();
}

} // namespace

OutputRecipeDialog::OutputRecipeDialog(const std::shared_ptr<OutputRecipeStore>& store, QWidget* parent)
    : QDialog(parent)
    , _store(store)
    , _snapshot(store->snapshot())
{
    setObjectName(str("OutputRecipeDialog"));
    setWindowTitle(tr("Output Recipes"));
    buildUi();
    populateList(QString());
    refresh();
}

OutputRecipeDialog::~OutputRecipeDialog()
{
}

QString
OutputRecipeDialog::currentRecipeId() const
{
    return _hasEntry ? _entry.recipe.id : QString();
}

bool
OutputRecipeDialog::isBusy() const
{
    return _busy;
}

QString
OutputRecipeDialog::lastError() const
{
    return _lastError;
}

OutputRecipe
OutputRecipeDialog::editedRecipe() const
{
    OutputRecipe r = _recipe;
    readFields(&r);

    return r;
}

void
OutputRecipeDialog::buildUi()
{
    QVBoxLayout* main = new QVBoxLayout(this);
    QSplitter* splitter = new QSplitter(Qt::Horizontal, this);
    main->addWidget(splitter, 1);

    QWidget* left = new QWidget(splitter);
    QVBoxLayout* leftLayout = new QVBoxLayout(left);
    leftLayout->setContentsMargins(0, 0, 0, 0);
    _list = new QTreeWidget(left);
    _list->setObjectName(str("recipeList"));
    _list->setHeaderHidden(true);
    _list->setRootIsDecorated(false);
    _list->setSelectionMode(QAbstractItemView::SingleSelection);
    leftLayout->addWidget(_list, 1);
    QHBoxLayout* listButtons = new QHBoxLayout();
    _duplicateButton = new QPushButton(tr("Duplicate"), left);
    _duplicateButton->setObjectName(str("duplicateButton"));
    _deleteButton = new QPushButton(tr("Delete"), left);
    _deleteButton->setObjectName(str("deleteButton"));
    _importButton = new QPushButton(tr("Import..."), left);
    _importButton->setObjectName(str("importButton"));
    _importButton->setToolTip(tr("Add a recipe file someone shared, with the profiles it carries."));
    _exportButton = new QPushButton(tr("Export..."), left);
    _exportButton->setObjectName(str("exportButton"));
    _exportButton->setToolTip(tr("Write this recipe to one file to share, optionally with its profiles."));
    listButtons->addWidget(_duplicateButton);
    listButtons->addWidget(_deleteButton);
    listButtons->addWidget(_importButton);
    listButtons->addWidget(_exportButton);
    leftLayout->addLayout(listButtons);

    QScrollArea* scroll = new QScrollArea(splitter);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    _fields = new QWidget(scroll);
    scroll->setWidget(_fields);
    QVBoxLayout* fieldsLayout = new QVBoxLayout(_fields);
    _origin = new QLabel(_fields);
    _origin->setObjectName(str("origin"));
    _origin->setWordWrap(true);
    _origin->setTextInteractionFlags(Qt::TextSelectableByMouse);
    fieldsLayout->addWidget(_origin);

    QFormLayout* form = new QFormLayout();
    fieldsLayout->addLayout(form);

    _name = new QLineEdit(_fields);
    _name->setObjectName(str("name"));
    form->addRow(tr("Name"), _name);
    _notes = new QPlainTextEdit(_fields);
    _notes->setObjectName(str("notes"));
    _notes->setMaximumHeight(70);
    _notes->setPlaceholderText(tr("Which lab, which paper, what to order."));
    form->addRow(tr("Notes"), _notes);

    _sizeMode = new QComboBox(_fields);
    _sizeMode->setObjectName(str("sizeMode"));
    _sizeMode->addItem(tr("Print Size"), int(OutputRecipe::eSizePrint));
    _sizeMode->addItem(tr("Long Edge in Pixels"), int(OutputRecipe::eSizeLongEdge));
    _sizeMode->addItem(tr("Full Size"), int(OutputRecipe::eSizeFull));
    _sizeMode->setToolTip(tr("Print Size fits the picture inside the print in either orientation; Full Size keeps every pixel."));
    form->addRow(tr("Size Mode"), _sizeMode);

    QHBoxLayout* printRow = new QHBoxLayout();
    _printWidth = new QDoubleSpinBox(_fields);
    _printWidth->setObjectName(str("printWidth"));
    _printHeight = new QDoubleSpinBox(_fields);
    _printHeight->setObjectName(str("printHeight"));
    for (QDoubleSpinBox* box : { _printWidth, _printHeight }) {
        box->setDecimals(2);
        box->setRange(0.01, 2540.);
        box->setToolTip(tr("Either orientation: a portrait picture fits a landscape print the other way round."));
    }
    _printUnit = new QComboBox(_fields);
    _printUnit->setObjectName(str("printUnit"));
    _printUnit->addItem(tr("in"), int(OutputRecipe::eUnitInch));
    _printUnit->addItem(tr("cm"), int(OutputRecipe::eUnitCentimetre));
    printRow->addWidget(new QLabel(tr("Print Width"), _fields));
    printRow->addWidget(_printWidth);
    printRow->addWidget(new QLabel(tr("Print Height"), _fields));
    printRow->addWidget(_printHeight);
    printRow->addWidget(new QLabel(tr("Print Unit"), _fields));
    printRow->addWidget(_printUnit);
    printRow->addStretch(1);
    form->addRow(tr("Print"), printRow);
    _ppi = new QDoubleSpinBox(_fields);
    _ppi->setObjectName(str("ppi"));
    _ppi->setDecimals(0);
    _ppi->setRange(1., 10000.);
    _ppi->setToolTip(tr("Pixels per inch the lab prints at, whatever the print unit."));
    form->addRow(tr("PPI"), _ppi);
    _longEdge = new QSpinBox(_fields);
    _longEdge->setObjectName(str("longEdge"));
    _longEdge->setRange(1, 131072);
    form->addRow(tr("Long Edge"), _longEdge);

    const char* const profileNames[2] = { "fileProfile", "proofProfile" };
    const QString profileLabels[2] = { tr("File Profile"), tr("Proof Profile") };
    const QString profileTips[2] = {
        tr("The colour space the file is written in, and the profile embedded in it. Most labs want sRGB."),
        tr("Your paper's profile, from the lab or the paper maker. The proof shows the print through it; the file is not converted to it."),
    };
    for (int role = 0; role < 2; ++role) {
        QVBoxLayout* box = new QVBoxLayout();
        QHBoxLayout* row = new QHBoxLayout();
        _profileCombo[role] = new QComboBox(_fields);
        _profileCombo[role]->setObjectName(str(profileNames[role]));
        _profileCombo[role]->setToolTip(profileTips[role]);
        _profileCombo[role]->setMinimumContentsLength(32);
        _profileCombo[role]->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        row->addWidget(_profileCombo[role], 1);
        _useNewProfile[role] = new QPushButton(tr("Use New Profile"), _fields);
        _useNewProfile[role]->setObjectName(str(profileNames[role]) + str("UseNew"));
        _useNewProfile[role]->setToolTip(tr("Switch to the profile that now has this name. Keeping the old one changes nothing."));
        row->addWidget(_useNewProfile[role]);
        box->addLayout(row);
        _profileInfo[role] = new QLabel(_fields);
        _profileInfo[role]->setObjectName(str(profileNames[role]) + str("Info"));
        _profileInfo[role]->setWordWrap(true);
        _profileInfo[role]->setTextInteractionFlags(Qt::TextSelectableByMouse);
        box->addWidget(_profileInfo[role]);
        form->addRow(profileLabels[role], box);
        QObject::connect(_profileCombo[role], QOverload<int>::of(&QComboBox::activated), this, [this, role](int) { onProfileActivated(role); });
        QObject::connect(_useNewProfile[role], &QPushButton::clicked, this, [this, role]() { onUseNewProfile(role); });
    }

    _fileType = new QComboBox(_fields);
    _fileType->setObjectName(str("fileType"));
    for (OutputRecipe::FileType t : { OutputRecipe::eFileJpeg, OutputRecipe::eFileTiff, OutputRecipe::eFilePng }) {
        _fileType->addItem(OutputRecipe::fileTypeLabel(t), int(t));
    }
    form->addRow(tr("File Type"), _fileType);
    _quality = new QSpinBox(_fields);
    _quality->setObjectName(str("quality"));
    _quality->setRange(1, 100);
    form->addRow(tr("Quality"), _quality);

    _advancedToggle = new QToolButton(_fields);
    _advancedToggle->setObjectName(str("advancedToggle"));
    _advancedToggle->setText(tr("Advanced"));
    _advancedToggle->setCheckable(true);
    _advancedToggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    _advancedToggle->setArrowType(Qt::RightArrow);
    fieldsLayout->addWidget(_advancedToggle);
    _advanced = new QWidget(_fields);
    _advanced->setObjectName(str("advancedGroup"));
    _advanced->setVisible(false);
    fieldsLayout->addWidget(_advanced);
    QObject::connect(_advancedToggle, &QToolButton::toggled, this, [this](bool on) {
        _advanced->setVisible(on);
        _advancedToggle->setArrowType(on ? Qt::DownArrow : Qt::RightArrow);
    });
    QFormLayout* adv = new QFormLayout(_advanced);

    _bitDepth = new QComboBox(_advanced);
    _bitDepth->setObjectName(str("bitDepth"));
    _bitDepth->addItem(tr("8-bit"), 8);
    _bitDepth->addItem(tr("16-bit"), 16);
    adv->addRow(tr("Bit Depth"), _bitDepth);

    const OutputRecipe::Intent intents[4] = { OutputRecipe::eIntentPerceptual, OutputRecipe::eIntentRelative, OutputRecipe::eIntentSaturation, OutputRecipe::eIntentAbsolute };
    _proofIntent = new QComboBox(_advanced);
    _proofIntent->setObjectName(str("proofIntent"));
    _fileIntent = new QComboBox(_advanced);
    _fileIntent->setObjectName(str("fileIntent"));
    for (OutputRecipe::Intent i : intents) {
        _proofIntent->addItem(OutputRecipe::intentLabel(i), int(i));
        _fileIntent->addItem(OutputRecipe::intentLabel(i), int(i));
    }
    QVBoxLayout* proofIntentBox = new QVBoxLayout();
    proofIntentBox->addWidget(_proofIntent);
    QLabel* proofIntentNote = new QLabel(tr("The lab prints with the intent it chooses; this one only sets how the proof shows it."), _advanced);
    proofIntentNote->setObjectName(str("proofIntentNote"));
    proofIntentNote->setWordWrap(true);
    proofIntentBox->addWidget(proofIntentNote);
    adv->addRow(tr("Proof Intent"), proofIntentBox);
    _proofBpc = new QCheckBox(_advanced);
    _proofBpc->setObjectName(str("proofBlackPointCompensation"));
    adv->addRow(tr("Proof Black Point Compensation"), _proofBpc);
    _fileIntent->setToolTip(tr("How colours outside the file profile are brought in when the picture is converted to it."));
    adv->addRow(tr("File Intent"), _fileIntent);
    _fileBpc = new QCheckBox(_advanced);
    _fileBpc->setObjectName(str("fileBlackPointCompensation"));
    adv->addRow(tr("File Black Point Compensation"), _fileBpc);
    for (QCheckBox* bpc : { _proofBpc, _fileBpc }) {
        bpc->setToolTip(tr("Maps black to the profile's black. Perceptual always does, so it is off there."));
    }
    _simulatePaperWhite = new QCheckBox(_advanced);
    _simulatePaperWhite->setObjectName(str("simulatePaperWhite"));
    _simulatePaperWhite->setToolTip(tr("Show the paper's own white in the proof. The ink's black comes with it."));
    adv->addRow(tr("Simulate Paper White"), _simulatePaperWhite);
    _simulateInkBlack = new QCheckBox(_advanced);
    _simulateInkBlack->setObjectName(str("simulateInkBlack"));
    adv->addRow(tr("Simulate Ink Black"), _simulateInkBlack);
    _embedProfile = new QCheckBox(_advanced);
    _embedProfile->setObjectName(str("embedProfile"));
    adv->addRow(tr("Embed Profile"), _embedProfile);
    _allowProofAsFile = new QCheckBox(_advanced);
    _allowProofAsFile->setObjectName(str("allowProofProfileAsFileProfile"));
    _allowProofAsFile->setToolTip(tr("Lets the file be converted to a printer profile, for a printer you drive yourself. Labs convert files themselves."));
    adv->addRow(tr("Allow Proof Profile As File Profile"), _allowProofAsFile);
    _pictureDisplay = new QLineEdit(_advanced);
    _pictureDisplay->setObjectName(str("pictureDisplay"));
    _pictureView = new QLineEdit(_advanced);
    _pictureView->setObjectName(str("pictureView"));
    for (QLineEdit* e : { _pictureDisplay, _pictureView }) {
        e->setPlaceholderText(tr("The project's own"));
    }
    _pictureView->setToolTip(tr("The display and view the picture is rendered through before it is converted to the file profile."));
    adv->addRow(tr("Picture Display"), _pictureDisplay);
    adv->addRow(tr("Picture View"), _pictureView);
    fieldsLayout->addStretch(1);

    splitter->addWidget(left);
    splitter->addWidget(scroll);
    splitter->setStretchFactor(0, 0);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes(QList<int>() << 320 << 760);

    _status = new QLabel(this);
    _status->setObjectName(str("status"));
    _status->setWordWrap(true);
    _status->setTextInteractionFlags(Qt::TextSelectableByMouse);
    main->addWidget(_status);
    QDialogButtonBox* buttons = new QDialogButtonBox(this);
    _saveButton = buttons->addButton(tr("Save"), QDialogButtonBox::AcceptRole);
    _saveButton->setObjectName(str("saveButton"));
    QPushButton* close = buttons->addButton(QDialogButtonBox::Close);
    close->setObjectName(str("closeButton"));
    main->addWidget(buttons);

    QObject::connect(_list, &QTreeWidget::itemSelectionChanged, this, &OutputRecipeDialog::onSelectionChanged);
    QObject::connect(_duplicateButton, &QPushButton::clicked, this, &OutputRecipeDialog::duplicateCurrent);
    QObject::connect(_deleteButton, &QPushButton::clicked, this, &OutputRecipeDialog::onDeleteClicked);
    QObject::connect(_importButton, &QPushButton::clicked, this, &OutputRecipeDialog::onImportClicked);
    QObject::connect(_exportButton, &QPushButton::clicked, this, &OutputRecipeDialog::onExportClicked);
    QObject::connect(_saveButton, &QPushButton::clicked, this, &OutputRecipeDialog::save);
    QObject::connect(close, &QPushButton::clicked, this, &QDialog::close);

    QObject::connect(_name, &QLineEdit::textChanged, this, &OutputRecipeDialog::onFieldChanged);
    QObject::connect(_notes, &QPlainTextEdit::textChanged, this, &OutputRecipeDialog::onFieldChanged);
    QObject::connect(_pictureDisplay, &QLineEdit::textChanged, this, &OutputRecipeDialog::onFieldChanged);
    QObject::connect(_pictureView, &QLineEdit::textChanged, this, &OutputRecipeDialog::onFieldChanged);
    for (QComboBox* c : { _sizeMode, _printUnit, _fileType, _bitDepth, _proofIntent, _fileIntent }) {
        QObject::connect(c, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &OutputRecipeDialog::onFieldChanged);
    }
    for (QDoubleSpinBox* s : { _printWidth, _printHeight, _ppi }) {
        QObject::connect(s, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, &OutputRecipeDialog::onFieldChanged);
    }
    for (QSpinBox* s : { _longEdge, _quality }) {
        QObject::connect(s, QOverload<int>::of(&QSpinBox::valueChanged), this, &OutputRecipeDialog::onFieldChanged);
    }
    for (QCheckBox* c : { _proofBpc, _fileBpc, _simulatePaperWhite, _simulateInkBlack, _embedProfile, _allowProofAsFile }) {
        QObject::connect(c, &QCheckBox::toggled, this, &OutputRecipeDialog::onFieldChanged);
    }

    resize(1100, 720);
}

void
OutputRecipeDialog::run(const std::function<Result(OutputRecipeStore&)>& work)
{
    if (_busy) {
        _lastError = tr("Another change is still being written.");
        _status->setText(_lastError);
        Q_EMIT operationFinished(false);

        return;
    }
    setBusy(true);
    const std::shared_ptr<OutputRecipeStore> store = _store;
    QFutureWatcher<Result>* watcher = new QFutureWatcher<Result>(this);
    QObject::connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher]() {
        const Result r = watcher->result();
        watcher->deleteLater();
        finish(r);
    });
    watcher->setFuture(QtConcurrent::run(QThreadPool::globalInstance(), [store, work]() { return work(*store); }));
}

void
OutputRecipeDialog::finish(const Result& result)
{
    _snapshot = _store->snapshot();
    QString refused;
    if (result.reload) {
        populateList(result.selectId);
    } else {
        OutputRecipe edited = editedRecipe();
        if (result.ok && (result.role == OutputRecipeStore::eRoleFile)) {
            const OutputRecipeStore::ProfileResolution res = _store->resolveProfile(result.ref, OutputRecipeStore::eRoleFile, edited.allowProofProfileAsFileProfile);
            if (res.status == OutputRecipeStore::ProfileResolution::eStatusUnusable) {
                refused = res.message;
            } else {
                edited.fileProfile = result.ref;
            }
        } else if (result.ok && (result.role == OutputRecipeStore::eRoleProof)) {
            edited.proofProfile = result.ref;
        }
        const bool had = _hasEntry;
        const OutputRecipeStore::Entry previous = _entry;
        populateList(had ? previous.recipe.id : QString());
        if (had && _hasEntry && (_entry.recipe.id == previous.recipe.id)) {
            _recipe = edited;
            loadFields(_recipe);
        }
    }
    setBusy(false);
    const bool ok = result.ok && refused.isEmpty();
    _lastError = result.ok ? refused : result.error;
    if (!ok) {
        _status->setText(str("<span style=\"color:#e06c5a\">%1</span>").arg(_lastError.toHtmlEscaped()));
    }
    Q_EMIT operationFinished(ok);
}

void
OutputRecipeDialog::setBusy(bool busy)
{
    _busy = busy;
    updateStates();
}

void
OutputRecipeDialog::refresh()
{
    const QString id = currentRecipeId();
    run([id](OutputRecipeStore& store) {
        store.refresh();
        Result r;
        r.ok = true;
        r.reload = true;
        r.selectId = id;

        return r;
    });
}

void
OutputRecipeDialog::populateList(const QString& selectId)
{
    _loading = true;
    _list->clear();
    QTreeWidgetItem* groups[3];
    const QString groupNames[3] = { tr("Shipped"), tr("Mine"), tr("Shared") };
    for (int i = 0; i < 3; ++i) {
        groups[i] = new QTreeWidgetItem(_list, QStringList(groupNames[i]));
        groups[i]->setData(0, kRoleKind, kKindGroup);
        groups[i]->setFlags(Qt::ItemIsEnabled);
        QFont f = groups[i]->font(0);
        f.setBold(true);
        groups[i]->setFont(0, f);
    }
    QTreeWidgetItem* select = nullptr;
    QTreeWidgetItem* first = nullptr;
    for (std::size_t i = 0; i < _snapshot->recipes.size(); ++i) {
        const OutputRecipeStore::Entry& e = _snapshot->recipes[i];
        QString text = e.recipe.name;
        QString tip = e.path.isEmpty() ? tr("Shipped with Natron; duplicate it to make your own.") : e.path;
        if (e.shadowed) {
            text = tr("%1 (shadowed)").arg(text);
            tip += str("\n") + tr("Not used: %1 has the same ID.").arg(e.shadowedBy);
        } else if (e.readOnly && (e.origin != OutputRecipeStore::eOriginShipped)) {
            text = tr("%1 (read-only)").arg(text);
        }
        QTreeWidgetItem* item = new QTreeWidgetItem(groups[int(e.origin)], QStringList(text));
        item->setData(0, kRoleKind, kKindRecipe);
        item->setData(0, kRoleIndex, int(i));
        item->setToolTip(0, tip);
        if (!first) {
            first = item;
        }
        if (!select && !e.shadowed && !selectId.isEmpty() && (e.recipe.id == selectId)) {
            select = item;
        }
    }
    if (!_snapshot->unreadable.empty()) {
        QTreeWidgetItem* group = new QTreeWidgetItem(_list, QStringList(tr("Unreadable")));
        group->setData(0, kRoleKind, kKindGroup);
        group->setFlags(Qt::ItemIsEnabled);
        for (std::size_t i = 0; i < _snapshot->unreadable.size(); ++i) {
            const OutputRecipeStore::Unreadable& u = _snapshot->unreadable[i];
            QTreeWidgetItem* item = new QTreeWidgetItem(group, QStringList(QFileInfo(u.path).fileName()));
            item->setData(0, kRoleKind, kKindUnreadable);
            item->setData(0, kRoleIndex, int(i));
            item->setToolTip(0, u.path + str("\n") + u.reason);
        }
    }
    for (int i = 0; i < 3; ++i) {
        groups[i]->setHidden((i != 0) && (groups[i]->childCount() == 0));
    }
    _list->expandAll();
    _loading = false;
    if (!select) {
        select = first;
    }
    if (select) {
        _list->setCurrentItem(select);
        select->setSelected(true);
    }
    onSelectionChanged();
}

void
OutputRecipeDialog::onSelectionChanged()
{
    if (_loading) {
        return;
    }
    const QList<QTreeWidgetItem*> items = _list->selectedItems();
    if (items.isEmpty()) {
        return;
    }
    const int kind = items.front()->data(0, kRoleKind).toInt();
    const int index = items.front()->data(0, kRoleIndex).toInt();
    if ((kind == kKindRecipe) && (index >= 0) && (index < int(_snapshot->recipes.size()))) {
        showEntry(&_snapshot->recipes[index], QString());
    } else if ((kind == kKindUnreadable) && (index >= 0) && (index < int(_snapshot->unreadable.size()))) {
        const OutputRecipeStore::Unreadable& u = _snapshot->unreadable[index];
        showEntry(nullptr, tr("%1 cannot be read and is left as it is: %2").arg(u.path, u.reason));
    }
}

void
OutputRecipeDialog::selectRecipe(const QString& id)
{
    for (QTreeWidgetItemIterator it(_list); *it; ++it) {
        if ((*it)->data(0, kRoleKind).toInt() != kKindRecipe) {
            continue;
        }
        const OutputRecipeStore::Entry& e = _snapshot->recipes[(*it)->data(0, kRoleIndex).toInt()];
        if (!e.shadowed && (e.recipe.id == id)) {
            _list->setCurrentItem(*it);
            (*it)->setSelected(true);

            return;
        }
    }
}

void
OutputRecipeDialog::showEntry(const OutputRecipeStore::Entry* entry, const QString& unreadableReason)
{
    if (!entry) {
        _hasEntry = false;
        _fields->setEnabled(false);
        _origin->setText(unreadableReason);
        updateStates();

        return;
    }
    _hasEntry = true;
    _entry = *entry;
    _recipe = entry->recipe;
    _originalName = _recipe.name;
    _fields->setEnabled(true);
    QString origin;
    if (entry->origin == OutputRecipeStore::eOriginShipped) {
        origin = tr("Shipped and read-only. Saving makes your own copy.");
    } else if (entry->shadowed) {
        origin = tr("%1 in %2, not used: %3 has the same ID. Saving makes a copy.").arg(originLabel(entry->origin), entry->path, entry->shadowedBy);
    } else if (entry->readOnly) {
        origin = tr("%1, read-only: %2. Saving makes your own copy.").arg(originLabel(entry->origin), entry->path);
    } else {
        origin = tr("%1: %2").arg(originLabel(entry->origin), entry->path);
    }
    _origin->setText(origin);
    loadFields(_recipe);
}

void
OutputRecipeDialog::loadFields(const OutputRecipe& r)
{
    _loading = true;
    if (_name->text() != r.name) {
        _name->setText(r.name);
    }
    if (_notes->toPlainText() != r.notes) {
        _notes->setPlainText(r.notes);
    }
    setComboData(_sizeMode, int(r.sizeMode));
    _printWidth->setValue(r.printWidth);
    _printHeight->setValue(r.printHeight);
    setComboData(_printUnit, int(r.printUnit));
    _ppi->setValue(r.ppi);
    _longEdge->setValue(r.longEdge);
    setComboData(_fileType, int(r.fileType));
    _quality->setValue(r.quality);
    setComboData(_bitDepth, r.bitDepth);
    setComboData(_proofIntent, int(r.proofIntent));
    _proofBpc->setChecked(r.proofBlackPointCompensation);
    setComboData(_fileIntent, int(r.fileIntent));
    _fileBpc->setChecked(r.fileBlackPointCompensation);
    _simulatePaperWhite->setChecked(r.simulatePaperWhite);
    _simulateInkBlack->setChecked(r.effectiveSimulateInkBlack());
    _embedProfile->setChecked(r.embedProfile);
    _allowProofAsFile->setChecked(r.allowProofProfileAsFileProfile);
    _pictureDisplay->setText(r.pictureDisplay);
    _pictureView->setText(r.pictureView);
    _loading = false;
    populateProfileCombo(OutputRecipeStore::eRoleFile);
    populateProfileCombo(OutputRecipeStore::eRoleProof);
    updateStates();
}

void
OutputRecipeDialog::readFields(OutputRecipe* r) const
{
    r->name = _name->text().trimmed();
    r->notes = _notes->toPlainText();
    r->sizeMode = OutputRecipe::SizeMode(_sizeMode->currentData().toInt());
    r->printWidth = _printWidth->value();
    r->printHeight = _printHeight->value();
    r->printUnit = OutputRecipe::PrintUnit(_printUnit->currentData().toInt());
    r->ppi = _ppi->value();
    r->longEdge = _longEdge->value();
    r->fileType = OutputRecipe::FileType(_fileType->currentData().toInt());
    r->quality = _quality->value();
    r->bitDepth = (r->fileType == OutputRecipe::eFileJpeg) ? 8 : _bitDepth->currentData().toInt();
    r->proofIntent = OutputRecipe::Intent(_proofIntent->currentData().toInt());
    r->proofBlackPointCompensation = _proofBpc->isChecked();
    r->fileIntent = OutputRecipe::Intent(_fileIntent->currentData().toInt());
    r->fileBlackPointCompensation = _fileBpc->isChecked();
    r->simulatePaperWhite = _simulatePaperWhite->isChecked();
    // While paper white forces the box on, it no longer shows the recipe's own setting.
    if (!r->simulatePaperWhite) {
        r->simulateInkBlack = _simulateInkBlack->isChecked();
    }
    r->embedProfile = _embedProfile->isChecked();
    r->allowProofProfileAsFileProfile = _allowProofAsFile->isChecked();
    r->pictureDisplay = _pictureDisplay->text().trimmed();
    r->pictureView = _pictureView->text().trimmed();
    OutputRecipe::ProfileRef ref;
    if (keyRef(_profileCombo[OutputRecipeStore::eRoleFile]->currentData().toString(), &ref)) {
        r->fileProfile = ref;
    }
    if (keyRef(_profileCombo[OutputRecipeStore::eRoleProof]->currentData().toString(), &ref)) {
        r->proofProfile = ref;
    }
}

void
OutputRecipeDialog::populateProfileCombo(int role)
{
    QComboBox* combo = _profileCombo[role];
    const OutputRecipeStore::ProfileRole storeRole = OutputRecipeStore::ProfileRole(role);
    const OutputRecipe::ProfileRef& current = (role == OutputRecipeStore::eRoleFile) ? _recipe.fileProfile : _recipe.proofProfile;
    const bool allow = _allowProofAsFile->isChecked();
    combo->blockSignals(true);
    combo->clear();
    if (storeRole == OutputRecipeStore::eRoleProof) {
        combo->addItem(tr("None"), str("none"));
    }
    for (IccProfile::Builtin b : { IccProfile::eBuiltinSRGB, IccProfile::eBuiltinAdobeRgb, IccProfile::eBuiltinDisplayP3 }) {
        combo->addItem(OutputRecipe::builtinLabel(b), refKey(OutputRecipe::ProfileRef::fromBuiltin(b)));
    }
    if (storeRole == OutputRecipeStore::eRoleFile) {
        combo->addItem(tr("Picture's Own Space"), str("picture"));
        combo->addItem(tr("Same as Proof Profile"), str("proof"));
        if (!allow) {
            disableItem(combo, combo->count() - 1, tr("Turn on Allow Proof Profile As File Profile, under Advanced, to convert the file to the paper's profile."));
        }
    }
    combo->insertSeparator(combo->count());
    std::set<QString> seen;
    for (const OutputRecipeStore::ProfileFile& p : _snapshot->profiles) {
        if (!p.profile) {
            combo->addItem(tr("%1 (unreadable)").arg(p.fileName), str(kKeyBad));
            disableItem(combo, combo->count() - 1, p.error);
            continue;
        }
        const QString key = refKey(OutputRecipe::ProfileRef::fromFile(p.fileName, p.profile->sha256Hex()));
        if (!seen.insert(key).second) {
            continue;
        }
        QString label = p.fileName;
        if (!p.profile->description().isEmpty() && (p.profile->description() != p.fileName)) {
            label += str("  ") + p.profile->description();
        }
        if (p.origin == OutputRecipeStore::eOriginShared) {
            label = tr("%1 (shared)").arg(label);
        }
        combo->addItem(label, key);
        const QString reason = OutputRecipeStore::unusableReason(*p.profile, storeRole, allow);
        if (!reason.isEmpty()) {
            disableItem(combo, combo->count() - 1, reason);
        } else {
            combo->setItemData(combo->count() - 1, p.path, Qt::ToolTipRole);
        }
    }
    const QString currentKey = refKey(current);
    if (combo->findData(currentKey) < 0) {
        const OutputRecipeStore::ProfileResolution res = _store->resolveProfile(current, storeRole, allow);
        QString label = current.displayName();
        if (res.status == OutputRecipeStore::ProfileResolution::eStatusMissing) {
            label = tr("%1 (missing)").arg(label);
        } else if (res.status == OutputRecipeStore::ProfileResolution::eStatusChanged) {
            label = tr("%1 (changed)").arg(label);
        }
        combo->addItem(label, currentKey);
    }
    combo->insertSeparator(combo->count());
    combo->addItem(tr("Choose File..."), str(kKeyChoose));
    setComboData(combo, currentKey);
    combo->blockSignals(false);
}

void
OutputRecipeDialog::onFieldChanged()
{
    if (_loading || !_hasEntry) {
        return;
    }
    const OutputRecipe::PrintUnit unit = OutputRecipe::PrintUnit(_printUnit->currentData().toInt());
    if (unit != _recipe.printUnit) {
        const double factor = OutputRecipe::unitsPerInch(unit) / OutputRecipe::unitsPerInch(_recipe.printUnit);
        _loading = true;
        _printWidth->setValue(_printWidth->value() * factor);
        _printHeight->setValue(_printHeight->value() * factor);
        _loading = false;
    }
    const bool allowChanged = _allowProofAsFile->isChecked() != _recipe.allowProofProfileAsFileProfile;
    readFields(&_recipe);
    if (allowChanged) {
        populateProfileCombo(OutputRecipeStore::eRoleFile);
    }
    _loading = true;
    _simulateInkBlack->setChecked(_recipe.effectiveSimulateInkBlack());
    if (_recipe.fileType == OutputRecipe::eFileJpeg) {
        setComboData(_bitDepth, 8);
    }
    _loading = false;
    updateStates();
}

void
OutputRecipeDialog::onProfileActivated(int role)
{
    const QString key = _profileCombo[role]->currentData().toString();
    if (key == str(kKeyChoose)) {
        const QString path = QFileDialog::getOpenFileName(this, tr("Choose an ICC Profile"), QString(), tr("ICC Profiles (*.icc *.icm *.ICC *.ICM);;All Files (*)"));
        if (path.isEmpty()) {
            populateProfileCombo(role);

            return;
        }
        importProfileForRole(path, role);

        return;
    }
    onFieldChanged();
}

void
OutputRecipeDialog::onUseNewProfile(int role)
{
    const OutputRecipe recipe = editedRecipe();
    const OutputRecipeStore::Usability u = _store->usability(recipe);
    const OutputRecipeStore::ProfileResolution& res = (role == OutputRecipeStore::eRoleFile) ? u.file : u.proof;
    if (!res.changedTo) {
        return;
    }
    _recipe = recipe;
    const OutputRecipe::ProfileRef ref = OutputRecipe::ProfileRef::fromProfile(*res.changedTo, QFileInfo(res.changedToPath).fileName());
    if ((role == OutputRecipeStore::eRoleFile) && (_recipe.fileProfile.kind != OutputRecipe::ProfileRef::eKindProof)) {
        _recipe.fileProfile = ref;
    } else {
        _recipe.proofProfile = ref;
    }
    loadFields(_recipe);
}

void
OutputRecipeDialog::importProfileForRole(const QString& path, int role)
{
    run([path, role](OutputRecipeStore& store) {
        Result r;
        r.ok = store.importProfile(path, &r.ref, &r.error);
        r.role = role;

        return r;
    });
}

bool
OutputRecipeDialog::currentIsReadOnly() const
{
    return !_hasEntry || _entry.readOnly || _entry.shadowed || (_entry.origin == OutputRecipeStore::eOriginShipped);
}

void
OutputRecipeDialog::updateStates()
{
    const bool has = _hasEntry;
    const OutputRecipe r = has ? editedRecipe() : OutputRecipe();
    _printWidth->setEnabled(r.sizeMode == OutputRecipe::eSizePrint);
    _printHeight->setEnabled(r.sizeMode == OutputRecipe::eSizePrint);
    _printUnit->setEnabled(r.sizeMode == OutputRecipe::eSizePrint);
    _ppi->setEnabled(r.sizeMode == OutputRecipe::eSizePrint);
    _longEdge->setEnabled(r.sizeMode == OutputRecipe::eSizeLongEdge);
    _quality->setEnabled(r.fileType == OutputRecipe::eFileJpeg);
    _bitDepth->setEnabled(r.fileType != OutputRecipe::eFileJpeg);
    _bitDepth->setToolTip((r.fileType == OutputRecipe::eFileJpeg) ? tr("JPEG files are 8-bit.") : QString());
    _proofBpc->setEnabled(r.proofIntent != OutputRecipe::eIntentPerceptual);
    _fileBpc->setEnabled(r.fileIntent != OutputRecipe::eIntentPerceptual);
    _simulateInkBlack->setEnabled(!r.simulatePaperWhite);

    const std::vector<OutputRecipe::Check> checks = r.validate();
    const bool errors = OutputRecipe::hasErrors(checks);
    _saveButton->setText(currentIsReadOnly() ? tr("Save Copy") : tr("Save"));
    _saveButton->setEnabled(has && !_busy && !errors);
    _duplicateButton->setEnabled(has && !_busy);
    _deleteButton->setEnabled(has && !_busy && !currentIsReadOnly());
    _exportButton->setEnabled(has && !_busy && !_entry.shadowed);
    _importButton->setEnabled(!_busy);
    _list->setEnabled(!_busy);
    if (!has) {
        for (int role = 0; role < 2; ++role) {
            _profileInfo[role]->clear();
            _useNewProfile[role]->setVisible(false);
        }
        _status->clear();

        return;
    }

    const OutputRecipeStore::Usability u = _store->usability(r);
    for (int role = 0; role < 2; ++role) {
        const OutputRecipeStore::ProfileResolution& res = (role == OutputRecipeStore::eRoleFile) ? u.file : u.proof;
        QStringList lines;
        if (res.profile) {
            const IccProfile& p = *res.profile;
            lines << p.description().toHtmlEscaped();
            const IccProfile::Lab& w = p.paperWhite();
            lines << tr("Paper white L %1 a %2 b %3, %4 %5 profile")
                         .arg(w.L, 0, 'f', 1)
                         .arg(w.a, 0, 'f', 1)
                         .arg(w.b, 0, 'f', 1)
                         .arg(classLabel(p), kindLabel(p));
        }
        const bool bad = (res.status == OutputRecipeStore::ProfileResolution::eStatusMissing) || (res.status == OutputRecipeStore::ProfileResolution::eStatusUnusable) || ((role == OutputRecipeStore::eRoleFile) && (res.status == OutputRecipeStore::ProfileResolution::eStatusNone));
        if (!res.message.isEmpty()) {
            lines << (bad ? str("<span style=\"color:#e06c5a\">%1</span>") : str("<i>%1</i>")).arg(res.message.toHtmlEscaped());
        }
        _profileInfo[role]->setText(lines.join(str("<br>")));
        _useNewProfile[role]->setVisible((res.status == OutputRecipeStore::ProfileResolution::eStatusChanged) && res.changedTo);
    }

    QStringList status;
    for (const OutputRecipe::Check& c : checks) {
        if (c.level == OutputRecipe::Check::eLevelNote) {
            continue;
        }
        const char* colour = (c.level == OutputRecipe::Check::eLevelError) ? "#e06c5a" : "#d9a441";
        status << str("<span style=\"color:%1\">%2</span>").arg(str(colour), c.message.toHtmlEscaped());
    }
    if (!errors && !u.exportUsable) {
        status << str("<span style=\"color:#e06c5a\">%1</span>").arg(u.exportMessage.toHtmlEscaped());
    }
    if (!u.proofUsable && !u.proofMessage.isEmpty()) {
        status << u.proofMessage.toHtmlEscaped();
    }
    _status->setText(status.join(str("<br>")));
}

void
OutputRecipeDialog::save()
{
    if (!_hasEntry) {
        return;
    }
    OutputRecipe recipe = editedRecipe();
    if (currentIsReadOnly()) {
        const QString name = (recipe.name == _originalName) ? _store->copyName(recipe.name) : recipe.name;
        recipe = recipe.duplicate(name);
    }
    run([recipe](OutputRecipeStore& store) {
        Result r;
        OutputRecipe saved;
        r.ok = store.saveRecipe(recipe, &saved, &r.error);
        r.reload = r.ok;
        r.selectId = saved.id;

        return r;
    });
}

void
OutputRecipeDialog::duplicateCurrent()
{
    if (!_hasEntry) {
        return;
    }
    const OutputRecipe source = _entry.recipe;
    const bool shadowed = _entry.shadowed;
    const QString name = _store->copyName(source.name);
    run([source, shadowed, name](OutputRecipeStore& store) {
        Result r;
        OutputRecipe copy;
        r.ok = shadowed ? store.saveRecipe(source.duplicate(name), &copy, &r.error) : store.duplicateRecipe(source.id, &copy, &r.error);
        r.reload = r.ok;
        r.selectId = copy.id;

        return r;
    });
}

void
OutputRecipeDialog::deleteCurrent()
{
    if (!_hasEntry || currentIsReadOnly()) {
        return;
    }
    const QString id = _entry.recipe.id;
    run([id](OutputRecipeStore& store) {
        Result r;
        r.ok = store.deleteRecipe(id, &r.error);
        r.reload = true;

        return r;
    });
}

void
OutputRecipeDialog::onDeleteClicked()
{
    if (!_hasEntry) {
        return;
    }
    if (QMessageBox::question(this, tr("Delete Recipe"), tr("Delete \"%1\"? Its file is removed from %2.").arg(_entry.recipe.name, _entry.path)) == QMessageBox::Yes) {
        deleteCurrent();
    }
}

void
OutputRecipeDialog::exportCurrent(const QString& path, bool withProfiles)
{
    if (!_hasEntry) {
        return;
    }
    const QString id = _entry.recipe.id;
    run([id, path, withProfiles](OutputRecipeStore& store) {
        Result r;
        r.ok = store.exportRecipe(id, path, withProfiles, &r.error);

        return r;
    });
}

void
OutputRecipeDialog::onExportClicked()
{
    if (!_hasEntry) {
        return;
    }
    const OutputRecipe& r = _entry.recipe;
    bool withProfiles = false;
    if ((r.fileProfile.kind == OutputRecipe::ProfileRef::eKindFile) || (r.proofProfile.kind == OutputRecipe::ProfileRef::eKindFile)) {
        QMessageBox box(QMessageBox::Question, tr("Export Recipe"),
                        tr("Include the ICC profiles this recipe uses?\n\nA profile belongs to the lab or the paper maker who made it: share it only where they allow it."),
                        QMessageBox::NoButton, this);
        QPushButton* with = box.addButton(tr("With Profiles"), QMessageBox::AcceptRole);
        QPushButton* without = box.addButton(tr("Recipe Only"), QMessageBox::AcceptRole);
        box.addButton(QMessageBox::Cancel);
        box.exec();
        if ((box.clickedButton() != with) && (box.clickedButton() != without)) {
            return;
        }
        withProfiles = (box.clickedButton() == with);
    }
    const QString path = QFileDialog::getSaveFileName(this, tr("Export Recipe"), r.name + str(".json"), tr("Output Recipes (*.json)"));
    if (!path.isEmpty()) {
        exportCurrent(path, withProfiles);
    }
}

void
OutputRecipeDialog::importRecipeFile(const QString& path)
{
    run([path](OutputRecipeStore& store) {
        Result r;
        OutputRecipe imported;
        r.ok = store.importRecipe(path, &imported, &r.error);
        r.reload = r.ok;
        r.selectId = imported.id;

        return r;
    });
}

void
OutputRecipeDialog::onImportClicked()
{
    const QString path = QFileDialog::getOpenFileName(this, tr("Import Recipe"), QString(), tr("Output Recipes (*.json)"));
    if (!path.isEmpty()) {
        importRecipeFile(path);
    }
}

NATRON_NAMESPACE_EXIT
