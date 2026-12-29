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
#include <utility>
#include <vector>

#include <QAction>
#include <QColor>
#include <QHBoxLayout>
#include <QList>
#include <QMenu>
#include <QString>
#include <QTreeWidgetItem>
#include <QVBoxLayout>
#include <QWidget>

#include <gtest/gtest.h>

#include "Engine/ContentHasher.h"
#include "Engine/Curve.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobValueOverride.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKnobDrivers.h"
#include "Engine/Nodes/Transform/Transform.h"
#include "Engine/RotoCurveContext.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

#include "Gui/CurveGui.h"
#include "Gui/CurveWidget.h"
#include "Gui/DopeSheet.h"
#include "Gui/KnobGuiValue.h"
#include "Gui/SpinBox.h"

#include "GlobalModeTestSupport.h"

NATRON_NAMESPACE_USING

namespace {

// Gives base + time * slope at every frame.
class TestOverride
    : public KnobValueOverride {
public:
    TestOverride(double value,
                 double slope)
        : _value(value)
        , _slope(slope)
    {
    }

    virtual bool valueAt(double time,
                         double* out) const OVERRIDE FINAL
    {
        *out = _value + time * _slope;

        return true;
    }

    virtual void appendContentHash(ContentHasher& h) const OVERRIDE FINAL
    {
        h.appendDouble(_value);
        h.appendDouble(_slope);
    }

private:
    double _value;
    double _slope;
};

KnobValueOverridePtr
makeOverride(double value,
             double slope = 0.)
{
    return std::make_shared<const TestOverride>(value, slope);
}

// getSpinBox() is protected: naming it through a derived class is what allows taking its address.
class SpinBoxAccess
    : public KnobGuiValue {
public:
    static SpinBox* spinBox(const KnobGuiValue& gui,
                            int dimension)
    {
        SpinBox* box = 0;
        (gui.*(&SpinBoxAccess::getSpinBox))(dimension, &box, 0);

        return box;
    }
};

class DrivenKnobGui
    : public GlobalModeNodeTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        GlobalModeNodeTest::SetUp();
        _transform = create(PLUGINID_NATRON_TRANSFORM, PLUGIN_MAJOR_NATRON_TRANSFORM);
        ASSERT_TRUE(bool(_transform));
        _translate = doubleKnob(_transform, kTransformNodeParamTranslate);
        ASSERT_TRUE(bool(_translate));
    }

    virtual void TearDown() OVERRIDE
    {
        if (_driver) {
            _app->getCurveNetKnobDrivers()->setDriven(_driver, {});
        }
        if (_translate) {
            for (int i = 0; i < _translate->getDimension(); ++i) {
                (void)_translate->setValueOverride(i, KnobValueOverridePtr());
            }
        }
        _gui.reset();
        _panel.reset();
        _page.reset();
        _translate.reset();
        _driver.reset();
        _transform.reset();
        GlobalModeNodeTest::TearDown();
    }

    // The translate row with real widgets, as a settings panel builds it.
    void buildRow()
    {
        _page.reset(new QWidget);
        new QVBoxLayout(_page.get());
        _panel.reset(new GlobalModeTestContainer(_page.get()));
        _gui = std::make_shared<KnobGuiDouble>(_translate, _panel.get());
        _gui->initialize();

        QWidget* label = new QWidget(_page.get());
        QWidget* field = new QWidget(_page.get());
        QHBoxLayout* fieldLayout = new QHBoxLayout(field);
        fieldLayout->setContentsMargins(0, 0, 0, 0);
        _gui->createGUI(field, label, 0, 0, fieldLayout, true, 0, std::vector<KnobIPtr>());
        _page->layout()->addWidget(field);
        _panel->guis[_translate.get()] = _gui;
    }

    SpinBox* box(int dimension) const
    {
        KnobGuiDouble* value = dynamic_cast<KnobGuiDouble*>(_gui.get());

        return value ? SpinBoxAccess::spinBox(*value, dimension) : 0;
    }

    // Registers another node as the driver of a dimension, as an export does.
    void drive(int dimension)
    {
        _driver = create(PLUGINID_NATRON_TRANSFORM, PLUGIN_MAJOR_NATRON_TRANSFORM);
        ASSERT_TRUE(bool(_driver));
        _app->getCurveNetKnobDrivers()->setDriven(_driver, { { KnobIPtr(_translate), dimension } });
        ASSERT_TRUE(_translate->setValueOverride(dimension, makeOverride(4., 0.5)));
    }

    static QAction* findAction(QMenu& menu,
                               const QString& name)
    {
        const QList<QAction*> actions = menu.findChildren<QAction*>(name);

        return actions.isEmpty() ? 0 : actions.front();
    }

    NodePtr _transform;
    NodePtr _driver;
    KnobDoublePtr _translate;
    std::unique_ptr<QWidget> _page;
    std::unique_ptr<GlobalModeTestContainer> _panel;
    KnobGuiPtr _gui;
};

} // namespace

TEST_F(DrivenKnobGui, ColourAndReadOnlyFollowOverride)
{
    buildRow();
    SpinBox* x = box(0);
    ASSERT_TRUE(x != 0);
    EXPECT_EQ(0, x->property("animation").toInt());
    EXPECT_FALSE(x->isReadOnly());

    ASSERT_TRUE(_translate->setValueOverride(0, makeOverride(4.)));
    EXPECT_EQ(4, x->property("animation").toInt());
    EXPECT_TRUE(x->isReadOnly());
    EXPECT_TRUE(_gui->toolTip().contains(QString::fromUtf8("Driven by")));

    ASSERT_TRUE(_translate->setValueOverride(0, KnobValueOverridePtr()));
    EXPECT_EQ(0, x->property("animation").toInt());
    EXPECT_FALSE(x->isReadOnly());
    EXPECT_FALSE(_gui->toolTip().contains(QString::fromUtf8("Driven by")));
}

TEST_F(DrivenKnobGui, ClearRestoresExpressionColour)
{
    ASSERT_NO_THROW(_translate->setExpression(0, "3", false, true));
    buildRow();
    SpinBox* x = box(0);
    ASSERT_TRUE(x != 0);
    EXPECT_EQ(3, x->property("animation").toInt());

    ASSERT_TRUE(_translate->setValueOverride(0, makeOverride(4.)));
    EXPECT_EQ(4, x->property("animation").toInt());
    EXPECT_TRUE(x->isReadOnly());

    ASSERT_TRUE(_translate->setValueOverride(0, KnobValueOverridePtr()));
    EXPECT_EQ(3, x->property("animation").toInt());
}

TEST_F(DrivenKnobGui, MenuHasGoToNetworkOnlyWhenDriven)
{
    buildRow();
    // The whole right-click menu reads the clipboard of the GUI application manager, which this
    // test binary does not run, so only the action that menu takes from here is built.
    QMenu menu;

    EXPECT_TRUE(_gui->addGoToCurveNetworkAction(&menu, 0) == 0);
    EXPECT_TRUE(findAction(menu, QString::fromUtf8("goToCurveNetwork")) == 0);

    drive(0);
    EXPECT_TRUE(_gui->addGoToCurveNetworkAction(&menu, 1) == 0);
    QAction* goTo = _gui->addGoToCurveNetworkAction(&menu, 0);
    ASSERT_TRUE(goTo != 0);
    EXPECT_TRUE(findAction(menu, QString::fromUtf8("goToCurveNetwork")) == goTo);
    EXPECT_EQ(0, goTo->data().toInt());
    menu.clear();

    ASSERT_TRUE(_translate->setValueOverride(0, KnobValueOverridePtr()));
    EXPECT_TRUE(_gui->addGoToCurveNetworkAction(&menu, 0) == 0);
    EXPECT_TRUE(findAction(menu, QString::fromUtf8("goToCurveNetwork")) == 0);
}

TEST_F(DrivenKnobGui, GoToSelectsDriver)
{
    buildRow();
    EXPECT_FALSE(bool(_gui->goToCurveNetwork(0)));

    drive(0);
    EXPECT_TRUE(_gui->goToCurveNetwork(0) == _driver);
    EXPECT_FALSE(bool(_gui->goToCurveNetwork(1)));
}

TEST_F(DrivenKnobGui, CurveEditorKeysNotEditableWhileDriven)
{
    CurvePtr curve = _translate->getCurve(ViewIdx(0), 0);
    ASSERT_TRUE(bool(curve));
    curve->addKeyFrame(KeyFrame(0., 1., 0., 0., eKeyframeTypeLinear));
    curve->addKeyFrame(KeyFrame(10., 2., 0., 0., eKeyframeTypeLinear));

    QWidget parent;
    CurveWidget* widget = new CurveWidget(nullptr, nullptr, TimeLinePtr(), &parent);
    std::shared_ptr<KnobCurveGui> curveGui = std::make_shared<KnobCurveGui>(widget, curve, KnobIPtr(_translate), RotoCurveContextPtr(),
                                                                            0, QString::fromUtf8("x"), QColor());
    EXPECT_TRUE(curveGui->isEditable());
    EXPECT_FALSE(curveGui->isKeysDimmed());

    ASSERT_TRUE(_translate->setValueOverride(0, makeOverride(4.)));
    EXPECT_FALSE(curveGui->isEditable());
    EXPECT_TRUE(curveGui->isKeysDimmed());
    EXPECT_EQ(2, curve->getKeyFramesCount());

    ASSERT_TRUE(_translate->setValueOverride(0, KnobValueOverridePtr()));
    EXPECT_TRUE(curveGui->isEditable());
}

TEST_F(DrivenKnobGui, CurveEditorEvaluateIsDriven)
{
    CurvePtr curve = _translate->getCurve(ViewIdx(0), 0);
    ASSERT_TRUE(bool(curve));
    curve->addKeyFrame(KeyFrame(0., 1., 0., 0., eKeyframeTypeLinear));
    curve->addKeyFrame(KeyFrame(10., 2., 0., 0., eKeyframeTypeLinear));

    QWidget parent;
    CurveWidget* widget = new CurveWidget(nullptr, nullptr, TimeLinePtr(), &parent);
    std::shared_ptr<KnobCurveGui> curveGui = std::make_shared<KnobCurveGui>(widget, curve, KnobIPtr(_translate), RotoCurveContextPtr(),
                                                                            0, QString::fromUtf8("x"), QColor());
    EXPECT_DOUBLE_EQ(1.5, curveGui->evaluate(false, 5.));

    ASSERT_TRUE(_translate->setValueOverride(0, makeOverride(4., 0.5)));
    const double frames[] = { 0., 5., 7.5, 20. };
    for (double frame : frames) {
        EXPECT_DOUBLE_EQ(_translate->getValueAtTime(frame, 0), curveGui->evaluate(false, frame));
        EXPECT_DOUBLE_EQ(4. + frame * 0.5, curveGui->evaluate(true, frame));
    }

    ASSERT_TRUE(_translate->setValueOverride(0, KnobValueOverridePtr()));
    EXPECT_DOUBLE_EQ(1.5, curveGui->evaluate(false, 5.));
}

TEST_F(DrivenKnobGui, DopeSheetSelectionSkipsDrivenKeys)
{
    CurvePtr curve = _translate->getCurve(ViewIdx(0), 0);
    ASSERT_TRUE(bool(curve));
    curve->addKeyFrame(KeyFrame(3., 1., 0., 0., eKeyframeTypeLinear));
    const KnobGuiPtr gui = container().guiFor(_translate);
    ASSERT_TRUE(bool(gui));

    QTreeWidgetItem item;
    DSKnobPtr row = std::make_shared<DSKnob>(0, &item, gui);
    const DopeSheetKey key(row, KeyFrame(3., 1.));
    DopeSheetSelectionModel selection(nullptr);

    ASSERT_TRUE(_translate->setValueOverride(0, makeOverride(4.)));
    EXPECT_TRUE(row->isDriven());
    EXPECT_TRUE(key.isLockedByDriver());
    // Move, warp, delete, paste and interpolation changes all leave display-only keys alone.
    EXPECT_TRUE(key.isDisplayOnly());
    selection.makeSelection(std::vector<DopeSheetKey>(1, key), std::vector<DSNodePtr>(), DopeSheetSelectionModel::SelectionTypeAdd);
    EXPECT_TRUE(selection.isEmpty());

    ASSERT_TRUE(_translate->setValueOverride(0, KnobValueOverridePtr()));
    EXPECT_FALSE(row->isDriven());
    EXPECT_FALSE(key.isDisplayOnly());
    selection.makeSelection(std::vector<DopeSheetKey>(1, key), std::vector<DSNodePtr>(), DopeSheetSelectionModel::SelectionTypeAdd);
    EXPECT_FALSE(selection.isEmpty());
}
