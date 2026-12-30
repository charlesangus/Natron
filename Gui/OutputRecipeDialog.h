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

#ifndef Gui_OutputRecipeDialog_h
#define Gui_OutputRecipeDialog_h

#include "Global/Macros.h"

#include <functional>
#include <memory>

#include <QDialog>
#include <QString>

#include "Engine/Output/OutputRecipeStore.h"

#include "Gui/GuiFwd.h"

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QSpinBox;
class QToolButton;
class QTreeWidget;
class QTreeWidgetItem;

NATRON_NAMESPACE_ENTER

/**
 * @brief Lists the output recipes and edits one at a time. Shipped, shadowed and read-only recipes
 * are saved as a copy. Every store call runs on the thread pool; the dialog only reads snapshots.
 **/
class OutputRecipeDialog : public QDialog {
    Q_OBJECT
    Q_PROPERTY(QString currentRecipeId READ currentRecipeId)
    Q_PROPERTY(bool busy READ isBusy)
    Q_PROPERTY(QString lastError READ lastError)

public:
    OutputRecipeDialog(const std::shared_ptr<OutputRecipeStore>& store, QWidget* parent);
    ~OutputRecipeDialog() override;

    QString currentRecipeId() const;
    bool isBusy() const;
    QString lastError() const;

    // The recipe as the fields show it now, saved or not.
    OutputRecipe editedRecipe() const;

Q_SIGNALS:
    // After every store call, including the first refresh.
    void operationFinished(bool ok);

public Q_SLOTS:
    void refresh();
    void selectRecipe(const QString& id);
    void save();
    void duplicateCurrent();
    void deleteCurrent();
    // role is OutputRecipeStore::ProfileRole.
    void importProfileForRole(const QString& path, int role);
    void exportCurrent(const QString& path, bool withProfiles);
    void importRecipeFile(const QString& path);

private Q_SLOTS:
    void onSelectionChanged();
    void onFieldChanged();
    void onProfileActivated(int role);
    void onUseNewProfile(int role);
    void onImportClicked();
    void onExportClicked();
    void onDeleteClicked();

private:
    struct Result {
        bool ok = false;
        QString error;
        // Reload the fields from the store, losing edits, and select this recipe.
        bool reload = false;
        QString selectId;
        OutputRecipe::ProfileRef ref;
        int role = -1;
    };

    void buildUi();
    void run(const std::function<Result(OutputRecipeStore&)>& work);
    void finish(const Result& result);
    void populateList(const QString& selectId);
    void showEntry(const OutputRecipeStore::Entry* entry, const QString& unreadableReason);
    void loadFields(const OutputRecipe& recipe);
    void readFields(OutputRecipe* recipe) const;
    void populateProfileCombo(int role);
    void updateStates();
    void setBusy(bool busy);
    bool currentIsReadOnly() const;

    std::shared_ptr<OutputRecipeStore> _store;
    OutputRecipeStore::SnapshotPtr _snapshot;
    OutputRecipe _recipe;
    OutputRecipeStore::Entry _entry;
    bool _hasEntry = false;
    bool _loading = false;
    bool _busy = false;
    QString _lastError;
    QString _originalName;

    QTreeWidget* _list = nullptr;
    QPushButton* _duplicateButton = nullptr;
    QPushButton* _deleteButton = nullptr;
    QPushButton* _importButton = nullptr;
    QPushButton* _exportButton = nullptr;
    QPushButton* _saveButton = nullptr;
    QWidget* _fields = nullptr;
    QLabel* _status = nullptr;
    QLabel* _origin = nullptr;

    QLineEdit* _name = nullptr;
    QPlainTextEdit* _notes = nullptr;
    QComboBox* _sizeMode = nullptr;
    QDoubleSpinBox* _printWidth = nullptr;
    QDoubleSpinBox* _printHeight = nullptr;
    QComboBox* _printUnit = nullptr;
    QDoubleSpinBox* _ppi = nullptr;
    QSpinBox* _longEdge = nullptr;
    QComboBox* _profileCombo[2] = { nullptr, nullptr };
    QLabel* _profileInfo[2] = { nullptr, nullptr };
    QPushButton* _useNewProfile[2] = { nullptr, nullptr };
    QComboBox* _fileType = nullptr;
    QSpinBox* _quality = nullptr;

    QToolButton* _advancedToggle = nullptr;
    QWidget* _advanced = nullptr;
    QComboBox* _bitDepth = nullptr;
    QComboBox* _proofIntent = nullptr;
    QCheckBox* _proofBpc = nullptr;
    QComboBox* _fileIntent = nullptr;
    QCheckBox* _fileBpc = nullptr;
    QCheckBox* _simulatePaperWhite = nullptr;
    QCheckBox* _simulateInkBlack = nullptr;
    QCheckBox* _embedProfile = nullptr;
    QCheckBox* _allowProofAsFile = nullptr;
    QLineEdit* _pictureDisplay = nullptr;
    QLineEdit* _pictureView = nullptr;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_OutputRecipeDialog_h
