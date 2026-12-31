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

#ifndef Gui_DockablePanel_h
#define Gui_DockablePanel_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <map>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QFrame>
#include <QTabWidget>
#include <QDialog>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Global/GlobalDefines.h"

#include "Engine/DockablePanelI.h"
#include "Engine/Markdown.h"

#include "Gui/GuiFwd.h"
#include "Gui/KnobGuiContainerHelper.h"
#include "Gui/LiveSessionUserMark.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief An abstract class that defines a dockable properties panel that can be found in the Property bin pane.
 **/
struct DockablePanelPrivate;
class DockablePanel
    : public QFrame
      , public KnobGuiContainerHelper
{
GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
GCC_DIAG_SUGGEST_OVERRIDE_ON

public:

    enum HeaderModeEnum
    {
        eHeaderModeFullyFeatured = 0,
        eHeaderModeReadOnlyName,
        eHeaderModeNoHeader
    };

    explicit DockablePanel(Gui* gui,
                           KnobHolder* holder,
                           QVBoxLayout* container,
                           HeaderModeEnum headerMode,
                           bool useScrollAreasForTabs,
                           KnobHolder* undoOwner,
                           const QString& initialName = QString(),
                           const QString& helpToolTip = QString(),
                           QWidget* parent = 0);

    virtual ~DockablePanel() OVERRIDE;

    bool isMinimized() const;
    QVBoxLayout* getContainer() const;
    bool isClosed() const;
    bool isFloating() const;

    /**
     * @brief Calls fn once the panel's next frame is on screen, at once when the panel is hidden, or
     * after a short wait when no paint reaches it. A later call replaces a call still waiting.
     **/
    void runAfterNextFrame(const std::function<void()>& fn);
    bool isHideUnmodified() const;

    /**
     * @brief True when the panel is open and expanded, and is either floating or the top panel of
     * its properties bin. Only such a panel puts keyframes on the timeline.
     **/
    bool isInForeground() const;

    /**
     * @brief True when the knob's page is the one the panel shows and every tab group enclosing the
     * knob shows its tab. A knob on no page is never shown, except on a panel without pages, which
     * shows everything at once.
     **/
    bool isKnobOnVisiblePage(const KnobIPtr& knob) const;

    /**
     * @brief True when the widget is on the page the panel shows, or outside the pages altogether.
     **/
    bool isWidgetOnVisiblePage(const QWidget* widget) const;

    void notifyForegroundChanged() const;

    /*Creates a new button and inserts it in the header
       at position headerPosition. You can then take
       the pointer to the Button to customize it the
       way you want. The ownership of the Button remains
       to the DockablePanel.*/
    Button* insertHeaderButton(int headerPosition);

    void insertHeaderWidget(int index, QWidget* widget);

    void appendHeaderWidget(QWidget* widget);

    QWidget* getHeaderWidget() const;

    /**
     * @brief Shows a dot in the header in the colour of each other live session user who has
     * this panel open.
     **/
    void setRemoteUsers(const LiveSessionUserMarks& users);

    ///MT-safe
    virtual QColor getCurrentColor() const
    {
        return Qt::black;
    }

    ///MT-safe
    void setCurrentColor(const QColor & c);

    void setOverlayColor(const QColor& c);

    QColor getOverlayColor() const;

    bool hasOverlayColor() const;

    void resetHostOverlayColor();

    /**
     * @brief Removes the node's user colour border, or resets a Backdrop to the default
     * backdrop colour. No-op outside a NodeSettingsPanel.
     **/
    void resetUserColor();

    virtual MultiInstancePanelPtr getMultiInstancePanel() const
    {
        return MultiInstancePanelPtr();
    }

    KnobHolder* getHolder() const;
    TrackerPanel* getTrackerPanel() const;

    void onGuiClosing();


    virtual Gui* getGui() const OVERRIDE FINAL WARN_UNUSED_RETURN;


    FloatingWidget* getFloatingWindow() const;

    void restoreHideUnmodifiedState(bool hideUnmodified);
    void restoreMinimizedState(bool minimized);

public:


    /**
     * @brief When called, all knobs will go into the same page which will appear as a plain Widget and not as a tab
     **/
    void turnOffPages();

    void setPluginIcon(const QIcon& icon, int logicalSize);

    void setPluginIDAndVersion(const std::string& pluginLabel,
                               const std::string& pluginID,
                               const std::string& pluginDesc,
                               unsigned int version);

    virtual void refreshTabWidgetMaxHeight() OVERRIDE FINAL;
    virtual bool isPagingEnabled() const OVERRIDE FINAL;
    virtual bool canDeferKnobRows() const OVERRIDE FINAL;
    virtual bool useScrollAreaForTabs() const OVERRIDE FINAL;
    virtual void onKnobsInitialized() OVERRIDE FINAL;

    virtual void setPyPlugUIEnabled(bool enabled);

    /**
     * @brief The in-panel user knob editor, or null when the holder has no user knobs to edit here
     **/
    KnobEditMode* getKnobEditMode() const;

    /**
     * @brief The column holding the pages, where the knob editor adds its palette and property section
     **/
    QVBoxLayout* getPagesColumnLayout() const;

    QTabWidget* getTabWidget() const;

    /**
     * @brief Whether the user knobs of the holder may be edited now
     **/
    bool canEditUserKnobs() const;

private:
    virtual bool showsEmptyUserPages() const OVERRIDE FINAL;

    virtual void refreshUndoRedoButtonsEnabledNess(bool canUndo, bool canRedo) OVERRIDE FINAL;
    virtual QWidget* createKnobHorizontalFieldContainer(QWidget* parent) const OVERRIDE FINAL;
    virtual QWidget* getPagesContainer() const OVERRIDE FINAL;
    virtual QWidget* createPageMainWidget(QWidget* parent) const OVERRIDE FINAL;
    virtual void addPageToPagesContainer(const KnobPageGuiPtr& page) OVERRIDE FINAL;
    virtual void removePageFromContainer(const KnobPageGuiPtr& page) OVERRIDE FINAL;
    virtual void setPagesOrder(const std::list<KnobPageGuiPtr>& order, const KnobPageGuiPtr& curPage, bool restorePageIndex) OVERRIDE FINAL;
    virtual void onKnobsRecreated() OVERRIDE FINAL;
    virtual void onPageActivated(const KnobPageGuiPtr& page) OVERRIDE FINAL;
    virtual void refreshCurrentPage() OVERRIDE FINAL;
    virtual void onPageLabelChanged(const KnobPageGuiPtr& page) OVERRIDE FINAL;

public Q_SLOTS:

    void onPageIndexChanged(int index);

    /*Internal slot, not meant to be called externally.*/
    void closePanel();

    /*Internal slot, not meant to be called externally.*/
    void minimizeOrMaximize(bool toggled);

    /*Internal slot, not meant to be called externally.*/
    void showHelp();

    ///Set the name on the line-edit/label header
    void setName(const QString & str);

    /*Internal slot, not meant to be called externally.*/
    void onUndoClicked();

    /*Internal slot, not meant to be called externally.*/
    void onRedoPressed();

    void onRestoreDefaultsButtonClicked();

    void onLineEditNameEditingFinished();

    FloatingWidget* floatPanel();

    // Opens the panel through the regular open path, unminimized and floating, without docking it.
    FloatingWidget* openFloating();

    void onColorButtonClicked();

    void onOverlayButtonClicked();

    void onColorDialogColorChanged(const QColor & color);

    void onOverlayColorDialogColorChanged(const QColor& color);

    void setClosed(bool closed);

    void onRightClickMenuRequested(const QPoint & pos);

    void setKeyOnAllParameters();
    void removeAnimationOnAllParameters();

    void onCenterButtonClicked();

    void onHideUnmodifiedButtonClicked(bool checked);

    void onEditParametersActionTriggered();

    void onEditButtonClicked(bool checked);

    void refreshEditButton();

    void onNodeScriptChanged(const QString& label);

    void onEnterInGroupClicked();

    void onSubGraphEditionChanged(bool editable);


Q_SIGNALS:

    /*emitted when the panel is clicked*/
    void selected();

    /*emitted when the name changed on the line edit*/
    void nameChanged(QString);

    /*emitted when the user pressed undo*/
    void undoneChange();

    /*emitted when the user pressed redo*/
    void redoneChange();

    /*emitted when the panel is minimized*/
    void minimized();

    /*emitted when the panel is maximized*/
    void maximized();

    void closeChanged(bool closed);

    void colorChanged(QColor);

protected:
    bool isHolderEditable() const;

    /**
     * @brief Called when the "center on..." button is clicked
     **/
    virtual void centerOnItem() {}

    virtual RotoPanel* initializeRotoPanel()
    {
        return NULL;
    }

    virtual TrackerPanel* initializeTrackerPanel()
    {
        return NULL;
    }

    virtual void initializeExtraGui(QVBoxLayout* /*layout*/)
    {
    }

private:

    void setClosedInternal(bool c);

    void attachFloatingWindow();
    void releaseFloatingWindow();

    bool isPageVisible(const KnobPagePtr& page) const;

    void initializeKnobsInternal();
    virtual void mousePressEvent(QMouseEvent* e) OVERRIDE FINAL
    {
        Q_EMIT selected();
        QFrame::mousePressEvent(e);
    }

    virtual bool event(QEvent* e) OVERRIDE FINAL;

    QString helpString() const;

    void runAfterFrameCallback();

    std::unique_ptr<DockablePanelPrivate> _imp;
    bool _firstPaintLogged = false;
    std::function<void()> _afterNextFrame;
    unsigned _afterNextFrameGeneration = 0;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_DockablePanel_h
