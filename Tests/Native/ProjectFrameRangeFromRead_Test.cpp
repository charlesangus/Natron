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

#include <string>

#include <gtest/gtest.h>

#include <QFile>
#include <QString>
#include <QTemporaryDir>

#include <ofxImageEffect.h>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/IO/NativeRead.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_USING

namespace {
const char* const kFixture = NATRON_TESTS_FIXTURES_DIR "/flat-rgba-only.exr";
} // namespace

class ProjectFrameRangeFromReadTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
    }

    virtual void TearDown() OVERRIDE
    {
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    // Copies of one image as stem.<first>.exr to stem.<first + count - 1>.exr; returns the pattern.
    std::string writeSequence(const char* stem,
                              int first,
                              int count)
    {
        EXPECT_TRUE(_dir.isValid());
        for (int frame = first; frame < first + count; ++frame) {
            const QString path = _dir.filePath(QString::fromUtf8("%1.%2.exr").arg(QString::fromUtf8(stem)).arg(frame, 4, 10, QLatin1Char('0')));
            EXPECT_TRUE(QFile::copy(QString::fromUtf8(kFixture), path)) << path.toStdString();
        }

        return _dir.filePath(QString::fromUtf8("%1.####.exr").arg(QString::fromUtf8(stem))).toStdString();
    }

    NodePtr createRead(const std::string& file)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_READ), PLUGIN_MAJOR_NATRON_READ);
        if (node) {
            KnobFile* fileKnob = dynamic_cast<KnobFile*>(node->getKnobByName(kOfxImageEffectFileParamName).get());
            EXPECT_TRUE(fileKnob != NULL);
            if (fileKnob) {
                fileKnob->setValue(file);
            }
        }

        return node;
    }

    void setFile(const NodePtr& node,
                 const std::string& file)
    {
        KnobFile* fileKnob = dynamic_cast<KnobFile*>(node->getKnobByName(kOfxImageEffectFileParamName).get());
        ASSERT_TRUE(fileKnob != NULL);
        fileKnob->setValue(file);
    }

    KnobBool* lockKnob()
    {
        return dynamic_cast<KnobBool*>(getApp()->getProject()->getKnobByName("lockRange").get());
    }

    void saveResetAndLoad(const char* fileName)
    {
        ProjectPtr project = getApp()->getProject();
        const QString dirPath = _dir.path() + QLatin1Char('/');
        QString savedFilePath;
        ASSERT_TRUE(project->saveProject(dirPath, QString::fromUtf8(fileName), &savedFilePath));
        project->reset(false, true);
        ASSERT_TRUE(project->loadProject(dirPath, QString::fromUtf8(fileName)));
    }

    KnobInt* frameRangeKnob()
    {
        return dynamic_cast<KnobInt*>(getApp()->getProject()->getKnobByName("frameRange").get());
    }

    void expectRange(int first,
                     int last)
    {
        double projectFirst = 0., projectLast = 0.;
        getApp()->getProject()->getFrameRange(&projectFirst, &projectLast);
        EXPECT_EQ(first, (int)projectFirst);
        EXPECT_EQ(last, (int)projectLast);
    }

    bool isRangeEdited()
    {
        KnobBool* edited = dynamic_cast<KnobBool*>(getApp()->getProject()->getKnobByName("frameRangeEdited").get());
        EXPECT_TRUE(edited != NULL);

        return edited && edited->getValue();
    }

    QTemporaryDir _dir;
};

TEST_F(ProjectFrameRangeFromReadTest, OnlyTheFirstReadSetsTheRange)
{
    expectRange(1, 250);
    EXPECT_FALSE(isRangeEdited());

    NodePtr first = createRead(writeSequence("first", 1, 3));
    ASSERT_TRUE(bool(first));
    expectRange(1, 3);
    EXPECT_TRUE(isRangeEdited());

    NodePtr second = createRead(writeSequence("second", 11, 5));
    ASSERT_TRUE(bool(second));
    expectRange(1, 3);

    // A new file in the first Read is no new first Read either.
    KnobFile* fileKnob = dynamic_cast<KnobFile*>(first->getKnobByName(kOfxImageEffectFileParamName).get());
    ASSERT_TRUE(fileKnob != NULL);
    fileKnob->setValue(writeSequence("third", 21, 4));
    expectRange(1, 3);
}

TEST_F(ProjectFrameRangeFromReadTest, ARangeTheUserEditedIsNeverChangedByARead)
{
    KnobInt* range = frameRangeKnob();
    ASSERT_TRUE(range != NULL);
    range->setValue(20, ViewSpec::all(), 0, eValueChangedReasonUserEdited, NULL);
    range->setValue(30, ViewSpec::all(), 1, eValueChangedReasonUserEdited, NULL);
    EXPECT_TRUE(isRangeEdited());

    ASSERT_TRUE(bool(createRead(writeSequence("seq", 1, 3))));
    expectRange(20, 30);
}

TEST_F(ProjectFrameRangeFromReadTest, ARangeTheUserSetBackToTheDefaultValuesStaysEdited)
{
    KnobInt* range = frameRangeKnob();
    ASSERT_TRUE(range != NULL);
    range->setValue(5, ViewSpec::all(), 0, eValueChangedReasonUserEdited, NULL);
    range->setValue(1, ViewSpec::all(), 0, eValueChangedReasonUserEdited, NULL);
    expectRange(1, 250);

    ASSERT_TRUE(bool(createRead(writeSequence("seq", 1, 3))));
    expectRange(1, 250);
}

TEST_F(ProjectFrameRangeFromReadTest, ARangeResetToItsDefaultIsSetByTheNextRead)
{
    ASSERT_TRUE(bool(createRead(writeSequence("first", 1, 3))));
    expectRange(1, 3);

    KnobInt* range = frameRangeKnob();
    ASSERT_TRUE(range != NULL);
    getApp()->getProject()->beginChanges();
    range->resetToDefaultValue(0);
    range->resetToDefaultValue(1);
    getApp()->getProject()->endChanges();
    expectRange(1, 250);
    EXPECT_FALSE(isRangeEdited());

    ASSERT_TRUE(bool(createRead(writeSequence("second", 11, 5))));
    expectRange(11, 15);
}

TEST_F(ProjectFrameRangeFromReadTest, ASingleImageLeavesTheRangeToTheNextRead)
{
    const QString still = _dir.filePath(QString::fromUtf8("still.exr"));
    ASSERT_TRUE(QFile::copy(QString::fromUtf8(kFixture), still));
    ASSERT_TRUE(bool(createRead(still.toStdString())));
    expectRange(1, 250);
    EXPECT_FALSE(isRangeEdited());

    ASSERT_TRUE(bool(createRead(writeSequence("seq", 7, 3))));
    expectRange(7, 9);
}

TEST_F(ProjectFrameRangeFromReadTest, ALockedRangeIsNeverSetByARead)
{
    KnobBool* lock = lockKnob();
    ASSERT_TRUE(lock != NULL);
    lock->setValue(true);

    ASSERT_TRUE(bool(createRead(writeSequence("seq", 1, 3))));
    expectRange(1, 250);
    EXPECT_FALSE(isRangeEdited());
}

TEST_F(ProjectFrameRangeFromReadTest, TheEditedFlagStaysHiddenAndUnsavedAfterAReset)
{
    // SetUp reset the project already.
    KnobIPtr edited = getApp()->getProject()->getKnobByName("frameRangeEdited");
    ASSERT_TRUE(bool(edited));
    EXPECT_TRUE(edited->getIsSecret());
    EXPECT_FALSE(edited->hasModificationsForSerialization());
}

TEST_F(ProjectFrameRangeFromReadTest, AReaderOutOfTheProjectLeavesTheRangeAlone)
{
    // As a file dialog's preview reader is created.
    CreateNodeArgs args(PLUGINID_NATRON_READ, NodeCollectionPtr());
    args.setProperty<int>(kCreateNodeArgsPropPluginVersion, PLUGIN_MAJOR_NATRON_READ, 0);
    args.setProperty<bool>(kCreateNodeArgsPropOutOfProject, true);
    args.setProperty<bool>(kCreateNodeArgsPropNoNodeGUI, true);
    args.setProperty<bool>(kCreateNodeArgsPropSilent, true);
    NodePtr preview = getApp()->createNode(args);
    ASSERT_TRUE(bool(preview));
    setFile(preview, writeSequence("preview", 1, 3));
    expectRange(1, 250);
    EXPECT_FALSE(isRangeEdited());

    ASSERT_TRUE(bool(createRead(writeSequence("seq", 11, 5))));
    expectRange(11, 15);
}

TEST_F(ProjectFrameRangeFromReadTest, ALoadedProjectKeepsTheRangeItSaved)
{
    ASSERT_TRUE(bool(createRead(writeSequence("seq", 1, 3))));
    expectRange(1, 3);
    ASSERT_TRUE(isRangeEdited());

    saveResetAndLoad("edited.ntpz");
    expectRange(1, 3);
    EXPECT_TRUE(isRangeEdited());
}

TEST_F(ProjectFrameRangeFromReadTest, LoadingAReadIsNoNewReadForAnUneditedRange)
{
    KnobBool* lock = lockKnob();
    ASSERT_TRUE(lock != NULL);
    lock->setValue(true);
    ASSERT_TRUE(bool(createRead(writeSequence("seq", 1, 3))));
    lock->setValue(false);
    expectRange(1, 250);
    ASSERT_FALSE(isRangeEdited());

    saveResetAndLoad("unedited.ntpz");
    expectRange(1, 250);
    EXPECT_FALSE(isRangeEdited());
}
