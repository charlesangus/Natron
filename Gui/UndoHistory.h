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

#ifndef NATRON_GUI_UNDOHISTORY_H
#define NATRON_GUI_UNDOHISTORY_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <memory>
#include <vector>

#include <QObject>
#include <QString>
#include <QStringList>
#include <QtGlobal>

#include "Engine/EngineFwd.h"

#include "Gui/GuiFwd.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Who an undo entry belongs to and which nodes' state it changes.
 *
 * The owner is the knob holder whose settings panel offers the entry through its own
 * undo/redo buttons, or null for entries only the global undo reaches. The touched set lists
 * the holders whose state the entry changes; the owner is always part of it. Nodes are keyed by
 * their effect instance, see holderForNode().
 **/
class UndoScope {
public:
    UndoScope();

    explicit UndoScope(KnobHolder* owner);

    KnobHolder* getOwner() const
    {
        return _owner;
    }

    const std::vector<KnobHolder*>& getTouched() const
    {
        return _touched;
    }

    void touch(KnobHolder* holder);

    void touchNode(const NodePtr& node);

    void touchKnob(const KnobIPtr& knob);

    /**
     * @brief Makes the only touched holder the owner, for edits that a single panel may offer.
     * Does nothing when several holders, or none, are touched.
     **/
    void ownByOnlyTouched();

    /**
     * @brief The holder that keys a node in scopes: its effect instance.
     **/
    static KnobHolder* holderForNode(const NodePtr& node);

    /**
     * @brief The holder that keys the knob's owner in scopes: the node's effect instance for
     * node knobs (including knobs held by a node's tracks), otherwise the knob's own holder.
     **/
    static KnobHolder* holderForKnob(const KnobIPtr& knob);

private:
    KnobHolder* _owner;
    std::vector<KnobHolder*> _touched;
};

struct UndoHistoryPrivate;

/**
 * @brief One chronological undo history for a project window.
 *
 * Commands are kept in push order. Global undo undoes the newest done entry and global redo
 * redoes the most recently undone one. A holder's filtered undo undoes its own newest entry,
 * but only when no later done entry touches that holder; filtered redo mirrors it on the undone
 * entries. Pushing a command drops every undone entry.
 *
 * A command is merged (QUndoCommand::id()/mergeWith()) only into the newest entry, and only when
 * both have the same owner. The history has no merge window of its own: the commands that fold
 * consecutive edits do so only within one gesture (see UndoGesture), so two separate edits of
 * the same thing are two entries in the global history and in every owner's view. Obsolete
 * commands, and commands whose owner or any touched holder has been destroyed, are skipped and
 * dropped instead of being executed.
 *
 * Edits that have no command pushed for them, those made from Python, are added with
 * recordApplied() while a step is open or a pushed command executes. A step makes one entry of
 * everything pushed and recorded in it; the records made while a pushed command executes (the
 * edits of the callbacks it fires) join that command's entry. Such an entry undoes its parts
 * newest first and redoes them in order.
 **/
class UndoHistory
    : public QObject {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    explicit UndoHistory(QObject* parent = 0);

    virtual ~UndoHistory();

    /**
     * @brief Runs cmd->redo() and records it, taking ownership of it. A push made while another
     * command is being executed by this history is executed but not recorded: the outer command
     * already covers it.
     **/
    void push(QUndoCommand* cmd, const UndoScope& scope = UndoScope());

    bool canUndo() const;
    bool canRedo() const;
    void undo();
    void redo();
    QString undoText() const;
    QString redoText() const;

    bool canUndo(KnobHolder* owner) const;
    bool canRedo(KnobHolder* owner) const;
    void undo(KnobHolder* owner);
    void redo(KnobHolder* owner);
    QString undoText(KnobHolder* owner) const;
    QString redoText(KnobHolder* owner) const;

    /**
     * @brief The newest entry if it is done, which is the only one a new command may merge into.
     **/
    const QUndoCommand* getLastCommand() const;

    /**
     * @brief Caps the number of entries, dropping the oldest first. 0 means no limit.
     **/
    void setUndoLimit(int limit);
    int getUndoLimit() const;

    int count() const;

    /**
     * @brief Deletes every entry. Called while a command is executing, it takes effect once that
     * command returns, and the pushed command is deleted with the rest.
     **/
    void clear();

    /**
     * @brief Drops every entry touching one of the nodes, which another user deleted. The node
     * may come back from their undo, but as another node to this history.
     **/
    void dropEntriesTouchingNodes(const QStringList& nodeIds);

    /**
     * @brief Notes that another user changed the nodes, for the entries touching them, until each
     * is next undone or redone.
     **/
    void noteRemoteEditOfNodes(const QStringList& nodeIds);

    /**
     * @brief Deletes every undone entry, as a push does, so that what was undone can no longer be
     * redone. Does nothing while a command executes or an entry is undone or redone.
     **/
    void discardUndone();

    /**
     * @brief Opens a step that gathers what is pushed and recorded until the matching closeStep()
     * into one entry, labelled text unless it ends up holding a single command, which keeps its
     * own text when keepsText is false. A step opened inside an open step or an executing pushed
     * command adds to it; a keepsText one opened directly inside a step whose own keepsText is false
     * replaces that step's text and makes it keep it, so the first such inner step names the entry
     * and an outer keepsText step is never renamed. One opened while an entry is undone or redone gathers nothing.
     **/
    void openStep(const QString& text,
                  bool keepsText = false);

    void closeStep();

    bool isStepOpen() const;

    /**
     * @brief Whether recordApplied() keeps what it is given: a step is open or a pushed command
     * executes, and no entry is being undone or redone.
     **/
    bool isCapturing() const;

    /**
     * @brief Whether an entry is being undone or redone.
     **/
    bool isReplaying() const;

    /**
     * @brief Changes each time a step or a pushed command opens with nothing open around it.
     **/
    quint64 getCaptureSerial() const;

    /**
     * @brief Adds cmd, whose edit has already been made, to the open step or to the executing
     * pushed command, taking ownership of it. Deletes it when not capturing.
     **/
    void recordApplied(QUndoCommand* cmd, const UndoScope& scope);

    /**
     * @brief Called with true before and false after an entry that holds recorded edits besides
     * a pushed command is undone or redone.
     **/
    void setReplayHook(const std::function<void(bool)>& hook);

Q_SIGNALS:

    void changed();

    /**
     * @brief An entry touching a node another user changed since was undone or redone, restoring
     * this user's values over theirs.
     **/
    void replayedOverRemoteEdit(const QString& text, bool undone);

private:
    std::unique_ptr<UndoHistoryPrivate> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_GUI_UNDOHISTORY_H
