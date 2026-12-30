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

#include <memory>

#include <QCheckBox>
#include <QComboBox>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalSpy>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QTest>

#include <gtest/gtest.h>

#include "Engine/Output/OutputRecipeStore.h"
#include "Gui/OutputRecipeDialog.h"

NATRON_NAMESPACE_USING

namespace {

const char* const kLabSrgbId = "7586d2ab-eef5-45d6-8da5-5132f2618249";

QString
qs(const char* text)
{
    return QString::fromUtf8(text);
}

template <typename T>
T*
field(OutputRecipeDialog& dialog, const char* name)
{
    return dialog.findChild<T*>(qs(name));
}

bool
waitIdle(OutputRecipeDialog& dialog, QSignalSpy& spy)
{
    if (dialog.isBusy() && !spy.wait(10000)) {
        return false;
    }

    return !dialog.isBusy();
}

} // namespace

TEST(OutputRecipeDialog, EditingAShippedRecipeSavesACopy)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    OutputRecipeStore::Folders folders;
    folders.user = tmp.filePath(qs("OutputRecipes"));
    const std::shared_ptr<OutputRecipeStore> store = std::make_shared<OutputRecipeStore>(folders);

    OutputRecipeDialog dialog(store, nullptr);
    QSignalSpy spy(&dialog, SIGNAL(operationFinished(bool)));
    dialog.show();
    ASSERT_TRUE(waitIdle(dialog, spy));
    EXPECT_LE(dialog.frameGeometry().width(), 1920);
    EXPECT_LE(dialog.frameGeometry().height(), 1080);

    dialog.selectRecipe(qs(kLabSrgbId));
    ASSERT_EQ(qs(kLabSrgbId), dialog.currentRecipeId());
    QPushButton* save = field<QPushButton>(dialog, "saveButton");
    ASSERT_TRUE(save);
    EXPECT_TRUE(save->isEnabled());

    QComboBox* proofIntent = field<QComboBox>(dialog, "proofIntent");
    QCheckBox* proofBpc = field<QCheckBox>(dialog, "proofBlackPointCompensation");
    ASSERT_TRUE(proofIntent && proofBpc);
    proofIntent->setCurrentIndex(proofIntent->findData(int(OutputRecipe::eIntentPerceptual)));
    EXPECT_FALSE(proofBpc->isEnabled());
    proofIntent->setCurrentIndex(proofIntent->findData(int(OutputRecipe::eIntentRelative)));
    EXPECT_TRUE(proofBpc->isEnabled());

    QCheckBox* paperWhite = field<QCheckBox>(dialog, "simulatePaperWhite");
    QCheckBox* inkBlack = field<QCheckBox>(dialog, "simulateInkBlack");
    ASSERT_TRUE(paperWhite && inkBlack);
    paperWhite->setChecked(false);
    inkBlack->setChecked(false);
    paperWhite->setChecked(true);
    EXPECT_TRUE(inkBlack->isChecked());
    EXPECT_FALSE(inkBlack->isEnabled());
    EXPECT_FALSE(dialog.editedRecipe().simulateInkBlack);
    EXPECT_TRUE(dialog.editedRecipe().effectiveSimulateInkBlack());

    QSpinBox* quality = field<QSpinBox>(dialog, "quality");
    ASSERT_TRUE(quality);
    quality->setValue(80);
    spy.clear();
    save->click();
    ASSERT_TRUE(dialog.isBusy() ? spy.wait(10000) : spy.count() > 0);
    ASSERT_FALSE(spy.isEmpty());
    EXPECT_TRUE(spy.takeFirst().at(0).toBool()) << dialog.lastError().toStdString();

    const OutputRecipeStore::SnapshotPtr snap = store->snapshot();
    const OutputRecipeStore::Entry* original = snap->find(qs(kLabSrgbId));
    ASSERT_TRUE(original);
    EXPECT_EQ(95, original->recipe.quality);
    const OutputRecipeStore::Entry* copy = nullptr;
    for (const OutputRecipeStore::Entry& e : snap->recipes) {
        if (e.recipe.name == qs("Lab Print (sRGB) copy")) {
            copy = &e;
        }
    }
    ASSERT_TRUE(copy);
    EXPECT_EQ(OutputRecipeStore::eOriginUser, copy->origin);
    EXPECT_EQ(80, copy->recipe.quality);
    EXPECT_NE(qs(kLabSrgbId), copy->recipe.id);
    EXPECT_EQ(copy->recipe.id, dialog.currentRecipeId());
    EXPECT_EQ(qs("Lab Print (sRGB) copy"), field<QLineEdit>(dialog, "name")->text());
    EXPECT_EQ(qs("Save"), save->text());
}
