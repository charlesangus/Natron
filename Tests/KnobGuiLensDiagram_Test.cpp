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

#include "Global/Macros.h"

#include <memory>
#include <string>
#include <vector>

#include <QApplication>
#include <QCheckBox>
#include <QColor>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QPixmap>
#include <QThread>
#include <QToolButton>
#include <QUndoCommand>
#include <QUndoStack>
#include <QWidget>

#include <gtest/gtest.h>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/KnobTypes.h"
#include "Engine/Optics/Glass.h"
#include "Engine/Optics/LensDiagramData.h"
#include "Engine/Optics/Prescription.h"
#include "Engine/Optics/Trace.h"
#include "Engine/Optics/ZemaxParser.h"
#include "Engine/Project.h"

#include "Gui/KnobGuiContainerI.h"
#include "Gui/KnobGuiLensDiagram.h"
#include "Gui/LensDiagramWidget.h"

NATRON_NAMESPACE_USING

namespace {

const double kFullFrameCornerMm = 21.6;

class LensDiagramTestContainer
    : public KnobGuiContainerI {
public:
    explicit LensDiagramTestContainer(QWidget* widget)
        : KnobGuiContainerI(widget)
    {
    }

    virtual Gui* getGui() const OVERRIDE FINAL
    {
        return 0;
    }

    virtual const QUndoCommand* getLastUndoCommand() const OVERRIDE FINAL
    {
        return undoStack.index() > 0 ? undoStack.command(undoStack.index() - 1) : 0;
    }

    virtual void pushUndoCommand(QUndoCommand* cmd) OVERRIDE FINAL
    {
        undoStack.push(cmd);
    }

    virtual KnobGuiPtr getKnobGui(const KnobIPtr& /*knob*/) const OVERRIDE FINAL
    {
        return KnobGuiPtr();
    }

    virtual int getItemsSpacingOnSameLine() const OVERRIDE FINAL
    {
        return 0;
    }

    QUndoStack undoStack;
};

// The Petzval lens wide open, with the given field heights traced.
Optics::LensDiagramData
petzvalData(double cornerHeight)
{
    Optics::LensDiagramData data;
    Optics::Prescription lens;
    if (!Optics::builtinLens("petzval100", &lens)) {
        return data;
    }
    const int stopIndex = lens.stopIndex();
    if (stopIndex < 0) {
        return data;
    }
    data.stopSemiDiameter = lens.surfaces[stopIndex].semiDiameter;
    data.system = std::make_shared<Optics::TraceSystem>(lens, Optics::GlassCatalogue::shared(), std::string(), 0.,
                                                        std::vector<double>(1, Optics::kWavelengthDNm));
    data.cornerHeight = cornerHeight;
    data.valid = true;

    return data;
}

// A test lens squeezed 2x in x by cylinders, wide open, with the given field heights traced.
Optics::LensDiagramData
anamorphicData(double cornerHeight)
{
    Optics::LensDiagramData data;
    Optics::Prescription lens;
    Optics::LensFileError error;
    if (!Optics::loadLensFile(NATRON_TESTS_FIXTURES_DIR "/optics/anamorphic_2x.zmx", &lens, &error)) {
        return data;
    }
    const int stopIndex = lens.stopIndex();
    if (stopIndex < 0) {
        return data;
    }
    data.stopSemiDiameter = lens.surfaces[stopIndex].semiDiameter;
    data.system = std::make_shared<Optics::TraceSystem>(lens, Optics::GlassCatalogue::shared(), std::string(), 0.,
                                                        std::vector<double>(1, Optics::kWavelengthDNm));
    data.cornerHeight = cornerHeight;
    data.anamorphic = true;
    data.valid = true;

    return data;
}

// Whether two diagrams draw the same elements and rays.
bool
sameDrawing(const LensDiagramGeometry& a,
            const LensDiagramGeometry& b)
{
    if ((a.elements.size() != b.elements.size()) || (a.rays.size() != b.rays.size())) {
        return false;
    }
    for (std::size_t i = 0; i < a.elements.size(); ++i) {
        if (a.elements[i] != b.elements[i]) {
            return false;
        }
    }
    for (std::size_t i = 0; i < a.rays.size(); ++i) {
        if (a.rays[i].points != b.rays[i].points) {
            return false;
        }
    }

    return true;
}

// Pixels that differ from the diagram's background.
int
drawnPixels(const QImage& image)
{
    const QImage argb = image.convertToFormat(QImage::Format_ARGB32);
    const QRgb background = QColor(32, 32, 32).rgb();
    int count = 0;

    for (int y = 0; y < argb.height(); ++y) {
        const QRgb* line = reinterpret_cast<const QRgb*>(argb.constScanLine(y));
        for (int x = 0; x < argb.width(); ++x) {
            if ((line[x] | 0xff000000u) != (background | 0xff000000u)) {
                ++count;
            }
        }
    }

    return count;
}

} // namespace

// A lens diagram knob on the project, its GUI built the way a properties page builds it: the
// header in the field column and the diagram in the full-width row below.
class LensDiagramKnobGui
    : public ::testing::Test {
protected:
    virtual void TearDown() OVERRIDE
    {
        _page.reset();
        _gui.reset();
        _container.reset();
        if (_knob) {
            _knob->setDataProvider(KnobLensDiagram::DataProvider());
        }
        _knob.reset();
    }

    void setData(const Optics::LensDiagramData& data)
    {
        _knob->setDataProvider([data](double) {
            return data;
        });
    }

    void build(const Optics::LensDiagramData& data)
    {
        AppInstancePtr app = appPTR->getTopLevelInstance();
        ASSERT_TRUE(bool(app));
        ProjectPtr project = app->getProject();
        ASSERT_TRUE(bool(project));

        _knob = AppManager::createKnob<KnobLensDiagram>(project.get(), std::string("Lens Diagram"), 1, false);
        ASSERT_TRUE(bool(_knob));
        _knob->setName("lensDiagram");
        setData(data);

        _page.reset(new QWidget());
        _page->setFixedWidth(600);
        QGridLayout* grid = new QGridLayout(_page.get());
        grid->setContentsMargins(0, 0, 0, 0);
        grid->setSpacing(0);

        _container.reset(new LensDiagramTestContainer(_page.get()));
        _gui.reset(new KnobGuiLensDiagram(_knob, _container.get()));
        _gui->initialize();

        QLabel* label = new QLabel(_page.get());
        label->setFixedWidth(80);
        grid->addWidget(label, 0, 0, Qt::AlignTop);

        _field = new QWidget(_page.get());
        QHBoxLayout* fieldLayout = new QHBoxLayout(_field);
        fieldLayout->setContentsMargins(0, 0, 0, 0);
        _gui->createGUI(_field, label, 0, 0, fieldLayout, true, 0, std::vector<KnobIPtr>());
        grid->addWidget(_field, 0, 1);

        QWidget* fullWidthRow = _gui->getFullWidthRowWidget();
        ASSERT_TRUE(fullWidthRow != nullptr);
        fullWidthRow->setParent(_page.get());
        grid->addWidget(fullWidthRow, 1, 0, 1, 2);
        grid->setRowStretch(2, 1);

        _page->show();
        ASSERT_TRUE(waitForTrace());
    }

    // Lets every trace end and its result reach the GUI.
    bool waitForTrace()
    {
        QElapsedTimer timer;
        timer.start();
        while (_gui->isComputing()) {
            if (timer.elapsed() > 30000) {
                return false;
            }
            QApplication::processEvents(QEventLoop::AllEvents, 20);
            QThread::msleep(2);
        }
        for (int i = 0; i < 3; ++i) {
            QApplication::processEvents();
        }

        return true;
    }

    // Knobs stay on the shared project between tests, so later tests get a numbered script name.
    QWidget* header() const
    {
        return _page->findChild<QWidget*>(QString::fromUtf8("LensDiagramHeader_") + QString::fromUtf8(_knob->getName().c_str()));
    }

    QImage drawing() const
    {
        return _gui->getDiagramWidget()->grab().toImage();
    }

    KnobLensDiagramPtr _knob;
    std::unique_ptr<QWidget> _page;
    std::unique_ptr<LensDiagramTestContainer> _container;
    std::shared_ptr<KnobGuiLensDiagram> _gui;
    QWidget* _field = 0;
};

TEST_F(LensDiagramKnobGui, DrawsTheTracedLens)
{
    build(petzvalData(kFullFrameCornerMm));
    LensDiagramWidget* diagram = _gui->getDiagramWidget();
    ASSERT_TRUE(diagram != nullptr);

    EXPECT_TRUE(_gui->isDataValid());
    EXPECT_TRUE(diagram->isVisible());
    EXPECT_TRUE(diagram->diagram().valid);
    EXPECT_EQ(30u, diagram->diagram().rays.size());
    EXPECT_EQ(TO_DPIY(KnobGuiLensDiagram::kDiagramHeight), diagram->height());
    EXPECT_GT(drawnPixels(drawing()), 1000);
}

TEST_F(LensDiagramKnobGui, ARefreshAfterTheProviderChangesReplacesTheDrawing)
{
    build(petzvalData(kFullFrameCornerMm));
    const QImage before = drawing();
    ASSERT_EQ(30u, _gui->getDiagramWidget()->diagram().rays.size());

    setData(petzvalData(0.));
    _knob->requestRefresh();
    ASSERT_TRUE(waitForTrace());

    EXPECT_EQ(15u, _gui->getDiagramWidget()->diagram().rays.size());
    const QImage after = drawing();
    EXPECT_GT(drawnPixels(after), 1000);
    EXPECT_TRUE(before != after);
}

TEST_F(LensDiagramKnobGui, OnlyTheLatestOfRapidRefreshesIsDrawn)
{
    build(petzvalData(kFullFrameCornerMm));

    setData(petzvalData(0.));
    _knob->requestRefresh();
    setData(petzvalData(kFullFrameCornerMm));
    _knob->requestRefresh();
    setData(petzvalData(0.));
    _knob->requestRefresh();
    ASSERT_TRUE(waitForTrace());

    EXPECT_EQ(15u, _gui->getDiagramWidget()->diagram().rays.size());
}

TEST_F(LensDiagramKnobGui, InvalidDataHidesTheRow)
{
    build(petzvalData(kFullFrameCornerMm));
    ASSERT_TRUE(header() != nullptr);
    EXPECT_TRUE(header()->isVisible());

    setData(Optics::LensDiagramData());
    _knob->requestRefresh();
    ASSERT_TRUE(waitForTrace());
    EXPECT_FALSE(_gui->isDataValid());
    EXPECT_FALSE(header()->isVisible());
    EXPECT_FALSE(_gui->getDiagramWidget()->isVisible());
    EXPECT_FALSE(_gui->getDiagramWidget()->diagram().valid);

    setData(petzvalData(kFullFrameCornerMm));
    _knob->requestRefresh();
    ASSERT_TRUE(waitForTrace());
    EXPECT_TRUE(header()->isVisible());
    EXPECT_TRUE(_gui->getDiagramWidget()->isVisible());
    EXPECT_EQ(30u, _gui->getDiagramWidget()->diagram().rays.size());
}

TEST_F(LensDiagramKnobGui, CollapsingHidesTheDiagramAndDefersTheTrace)
{
    build(petzvalData(kFullFrameCornerMm));
    QToolButton* collapse = _gui->getCollapseButton();
    ASSERT_TRUE(collapse != nullptr);
    EXPECT_EQ(Qt::DownArrow, collapse->arrowType());

    collapse->click();
    QApplication::processEvents();
    EXPECT_FALSE(_gui->isExpanded());
    EXPECT_EQ(Qt::RightArrow, collapse->arrowType());
    EXPECT_FALSE(_gui->getDiagramWidget()->isVisible());
    EXPECT_TRUE(header()->isVisible());

    setData(petzvalData(0.));
    _knob->requestRefresh();
    QApplication::processEvents();
    EXPECT_FALSE(_gui->isComputing());
    EXPECT_EQ(30u, _gui->getDiagramWidget()->diagram().rays.size());

    collapse->click();
    ASSERT_TRUE(waitForTrace());
    EXPECT_TRUE(_gui->isExpanded());
    EXPECT_TRUE(_gui->getDiagramWidget()->isVisible());
    EXPECT_EQ(15u, _gui->getDiagramWidget()->diagram().rays.size());
}

TEST_F(LensDiagramKnobGui, ARefreshWhileThePageIsHiddenWaitsForItToShow)
{
    build(petzvalData(kFullFrameCornerMm));
    ASSERT_EQ(30u, _gui->getDiagramWidget()->diagram().rays.size());

    _page->hide();
    QApplication::processEvents();
    setData(petzvalData(0.));
    _knob->requestRefresh();
    QApplication::processEvents();
    EXPECT_FALSE(_gui->isComputing());
    EXPECT_EQ(30u, _gui->getDiagramWidget()->diagram().rays.size());

    _page->show();
    ASSERT_TRUE(waitForTrace());
    EXPECT_EQ(15u, _gui->getDiagramWidget()->diagram().rays.size());
}

TEST_F(LensDiagramKnobGui, ThePlaneToggleIsOfferedOnlyForAnAnamorphicLens)
{
    build(petzvalData(kFullFrameCornerMm));
    QCheckBox* toggle = _gui->getMeridianToggle();
    ASSERT_TRUE(toggle != nullptr);
    EXPECT_FALSE(toggle->isVisible());

    const Optics::LensDiagramData anamorphic = anamorphicData(kFullFrameCornerMm);
    ASSERT_TRUE(anamorphic.valid);
    setData(anamorphic);
    _knob->requestRefresh();
    ASSERT_TRUE(waitForTrace());
    EXPECT_TRUE(toggle->isVisible());
    EXPECT_EQ(std::string("X-Z Plane"), toggle->text().toStdString());
    const LensDiagramGeometry yz = _gui->getDiagramWidget()->diagram();
    ASSERT_TRUE(yz.valid);

    toggle->setChecked(true);
    ASSERT_TRUE(waitForTrace());
    const LensDiagramGeometry xz = _gui->getDiagramWidget()->diagram();
    ASSERT_TRUE(xz.valid);
    EXPECT_FALSE(sameDrawing(yz, xz));
    EXPECT_GT(drawnPixels(drawing()), 1000);

    toggle->setChecked(false);
    ASSERT_TRUE(waitForTrace());
    EXPECT_TRUE(sameDrawing(yz, _gui->getDiagramWidget()->diagram()));

    toggle->setChecked(true);
    ASSERT_TRUE(waitForTrace());
    setData(petzvalData(kFullFrameCornerMm));
    _knob->requestRefresh();
    ASSERT_TRUE(waitForTrace());
    EXPECT_FALSE(toggle->isVisible());
    EXPECT_EQ(Optics::Meridian::YZ, KnobGuiLensDiagram::inputsFromData(petzvalData(kFullFrameCornerMm), Optics::Meridian::XZ).meridian);
}
