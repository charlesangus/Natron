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

#include <atomic>
#include <memory>
#include <string>

#include <QtCore/QCoreApplication>
#include <QtCore/QList>
#include <QtCore/QString>
#include <QtCore/QStringList>
#include <QtCore/QThread>
#include <QtGui/QMouseEvent>
#include <QtTest/QTest>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QWidget>

#include <gtest/gtest.h>

#include "Engine/Kernel/KernelDiagnostics.h"
#include "Gui/KernelCodeEdit.h"
#include "Gui/KernelFindBar.h"

NATRON_NAMESPACE_USING

namespace {

// Marks the first "bad" in the source. While closed, a diagnosis waits until it is opened.
class GatedDiagnoser
    : public KernelSourceDiagnoser {
public:
    virtual bool diagnoseKernelSource(const std::string& source,
                                      KernelCompileError& error) const OVERRIDE FINAL
    {
        started.fetch_add(1);
        while (!open.load()) {
            QThread::msleep(1);
        }
        const std::size_t at = source.find("bad");
        const bool clean = (at == std::string::npos);
        if (!clean) {
            error.line = 1;
            error.column = int(at) + 1;
            error.message = "bad here";
        }
        finished.fetch_add(1);

        return clean;
    }

    mutable std::atomic<int> started { 0 };
    mutable std::atomic<int> finished { 0 };
    std::atomic<bool> open { true };
};

void
recordStatuses(KernelCodeEdit& edit,
               QStringList* statuses)
{
    QObject::connect(&edit, &KernelCodeEdit::diagnosticStatusChanged, &edit, [statuses](const QString& status) {
        statuses->append(status);
    });
}

bool
isMarked(const KernelCodeEdit& edit)
{
    return !edit.diagnosticMessage().isEmpty();
}

} // namespace

TEST(KernelCodeEditSync, SharedEditorsShowTheMarkWithoutEchoingIt)
{
    const std::shared_ptr<GatedDiagnoser> diagnoser = std::make_shared<GatedDiagnoser>();
    KernelCodeEdit inlineEdit(KnobGuiPtr(), 0);
    KernelCodeEdit popout(KnobGuiPtr(), 0);
    inlineEdit.setDiagnoser(diagnoser);
    popout.setDiagnoser(diagnoser);
    QStringList inlineStatuses;
    QStringList popoutStatuses;
    recordStatuses(inlineEdit, &inlineStatuses);
    recordStatuses(popout, &popoutStatuses);

    inlineEdit.setCodeText(QString::fromUtf8("a = bad;"));
    ASSERT_TRUE(QTest::qWaitFor([&inlineEdit]() { return isMarked(inlineEdit); }, 5000));

    // Opened as KnobGuiString opens it: the mark shows at once, before the pop-out's own diagnosis.
    popout.setCodeText(inlineEdit.toPlainText());
    popout.copyDiagnosis(inlineEdit);
    KernelCodeEdit::shareDiagnoses(inlineEdit, popout);
    EXPECT_EQ(inlineEdit.diagnosticMessage(), popout.diagnosticMessage());

    // The pop-out's own diagnosis of the same text lands and is shared back without a change.
    ASSERT_TRUE(QTest::qWaitFor([&diagnoser]() { return diagnoser->finished.load() >= 2; }, 5000));
    QTest::qWait(50);
    EXPECT_EQ(1, inlineStatuses.size());
    EXPECT_EQ(1, popoutStatuses.size());

    // A fix typed in the pop-out reaches the inline editor through the mirror and the diagnosis.
    popout.setCodeText(QString::fromUtf8("a = good;"));
    inlineEdit.mirrorText(popout);
    EXPECT_EQ(popout.toPlainText(), inlineEdit.toPlainText());
    ASSERT_TRUE(QTest::qWaitFor([&]() { return !isMarked(inlineEdit) && !isMarked(popout); }, 5000));
    QTest::qWait(400);
    EXPECT_FALSE(isMarked(inlineEdit));
    EXPECT_FALSE(isMarked(popout));
    EXPECT_EQ(2, inlineStatuses.size());
    EXPECT_EQ(2, popoutStatuses.size());
}

TEST(KernelCodeEditSync, AMirrorDropsAMarkMadeForOlderText)
{
    const std::shared_ptr<GatedDiagnoser> diagnoser = std::make_shared<GatedDiagnoser>();
    KernelCodeEdit source(KnobGuiPtr(), 0);
    KernelCodeEdit mirror(KnobGuiPtr(), 0);
    source.setDiagnoser(diagnoser);

    source.setCodeText(QString::fromUtf8("x = bad;"));
    ASSERT_TRUE(QTest::qWaitFor([&source]() { return isMarked(source); }, 5000));

    // The source's mark still describes "x = bad;" until its own diagnosis of the new text lands.
    source.setCodeText(QString::fromUtf8("x = fine;"));
    mirror.mirrorText(source);
    EXPECT_EQ(source.toPlainText(), mirror.toPlainText());
    EXPECT_FALSE(isMarked(mirror));

    ASSERT_TRUE(QTest::qWaitFor([&source]() { return !isMarked(source); }, 5000));
    mirror.copyDiagnosis(source);
    EXPECT_FALSE(isMarked(mirror));
}

TEST(KernelCodeEditSync, ADiagnosisOfTextChangedSinceIsDropped)
{
    const std::shared_ptr<GatedDiagnoser> diagnoser = std::make_shared<GatedDiagnoser>();
    diagnoser->open.store(false);
    KernelCodeEdit edit(KnobGuiPtr(), 0);
    edit.setDiagnoser(diagnoser);
    QStringList statuses;
    recordStatuses(edit, &statuses);

    edit.setCodeText(QString::fromUtf8("y = bad;"));
    const bool startedFirst = QTest::qWaitFor([&diagnoser]() { return diagnoser->started.load() >= 1; }, 5000);
    edit.setCodeText(QString::fromUtf8("y = fine;"));
    diagnoser->open.store(true);
    ASSERT_TRUE(startedFirst);

    ASSERT_TRUE(QTest::qWaitFor([&diagnoser]() { return diagnoser->finished.load() >= 2; }, 5000));
    QTest::qWait(50);
    EXPECT_FALSE(isMarked(edit));
    EXPECT_TRUE(statuses.isEmpty()) << statuses.join(QLatin1Char('|')).toStdString();
}

TEST(KernelCodeEditSync, CopyingKeepsTheReceiversPendingDiagnosis)
{
    const std::shared_ptr<GatedDiagnoser> diagnoser = std::make_shared<GatedDiagnoser>();
    KernelCodeEdit typing(KnobGuiPtr(), 0);
    KernelCodeEdit other(KnobGuiPtr(), 0);
    typing.setDiagnoser(diagnoser);
    other.setCodeText(QString::fromUtf8("z = bad;"));

    typing.setCodeText(QString::fromUtf8("z = bad;"));
    typing.copyDiagnosis(other);
    EXPECT_TRUE(QTest::qWaitFor([&typing]() { return isMarked(typing); }, 5000));
}

TEST(KernelCodeEditSync, FindBarReplacementsCommitToTheKnob)
{
    QWidget window;
    KernelCodeEdit* edit = new KernelCodeEdit(KnobGuiPtr(), &window);
    KernelFindBar* bar = new KernelFindBar(edit, &window);
    window.show();
    int commits = 0;
    QObject::connect(edit, &KernelCodeEdit::editingFinished, edit, [&commits]() { ++commits; });

    edit->setCodeText(QString::fromUtf8("a + a + a"));
    bar->openBar(true);
    QLineEdit* findField = bar->findChild<QLineEdit*>(QString::fromUtf8("kernelFindField"));
    QLineEdit* replaceField = bar->findChild<QLineEdit*>(QString::fromUtf8("kernelReplaceField"));
    QPushButton* replaceOne = bar->findChild<QPushButton*>(QString::fromUtf8("kernelReplaceOne"));
    QPushButton* replaceAll = bar->findChild<QPushButton*>(QString::fromUtf8("kernelReplaceAll"));
    ASSERT_TRUE(findField != NULL);
    ASSERT_TRUE(replaceField != NULL);
    ASSERT_TRUE(replaceOne != NULL);
    ASSERT_TRUE(replaceAll != NULL);
    findField->setText(QString::fromUtf8("a"));
    replaceField->setText(QString::fromUtf8("b"));
    ASSERT_EQ(3, edit->findMatchCount());

    ASSERT_TRUE(edit->findNext(true));
    replaceOne->click();
    EXPECT_EQ(QString::fromUtf8("b + a + a"), edit->toPlainText());
    EXPECT_EQ(1, commits);

    replaceAll->click();
    EXPECT_EQ(QString::fromUtf8("b + b + b"), edit->toPlainText());
    EXPECT_EQ(2, commits);
}

TEST(KernelCodeEditSync, ADragCommitsTheHeightOnceOnRelease)
{
    QWidget window;
    KernelCodeEdit* edit = new KernelCodeEdit(KnobGuiPtr(), &window);
    KernelCodeResizeHandle* handle = new KernelCodeResizeHandle(edit, &window);
    window.show();
    QList<int> heights;
    QObject::connect(edit, &KernelCodeEdit::explicitHeightChanged, edit, [&heights](int height) { heights.append(height); });
    const int pressHeight = edit->height();

    QMouseEvent press(QEvent::MouseButtonPress, QPointF(5, 2), QPointF(5, 100), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(handle, &press);
    QMouseEvent moveA(QEvent::MouseMove, QPointF(5, 40), QPointF(5, 140), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(handle, &moveA);
    QMouseEvent moveB(QEvent::MouseMove, QPointF(5, 100), QPointF(5, 200), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(handle, &moveB);
    EXPECT_TRUE(heights.isEmpty());
    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(5, 100), QPointF(5, 200), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(handle, &release);

    ASSERT_EQ(1, heights.size());
    EXPECT_EQ(pressHeight + 100, heights.first());
    EXPECT_EQ(pressHeight + 100, edit->explicitHeight());
}
