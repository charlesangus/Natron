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

#ifndef NODEGRAPHUNDOREDO_H
#define NODEGRAPHUNDOREDO_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <list>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <QCoreApplication>
#include <QPointF>
#include <QPointer>
#include <QUndoCommand>

#include "Global/GlobalDefines.h"

#include "Engine/EngineFwd.h"

#include "Gui/ConnectorLayout.h"
#include "Gui/GuiFwd.h"
#include "Gui/UndoGesture.h"

#include "Engine/Link.h"
#include "Engine/ProjectMerge.h"
#include "Serialization/Ops/GraphOp.h"
#include "Serialization/SerializationFwd.h"

NATRON_NAMESPACE_ENTER

/**
 * This file gathers undo/redo command associated to the node graph. Each of them triggers an autosave when redone/undone
 * except the move command.
 **/


class MoveMultipleNodesCommand
    : public QUndoCommand
{
    Q_DECLARE_TR_FUNCTIONS(MoveMultipleNodesCommand)

public:

    MoveMultipleNodesCommand(const NodesGuiList & nodes,
                             double dx,
                             double dy,
                             QUndoCommand *parent = 0);
    virtual void undo();
    virtual void redo();

private:

    void move(double dx, double dy);

    bool _firstRedoCalled;
    std::list<NodeGuiWPtr> _nodes;
    double _dx, _dy;
};


/**
 * @class The first redo() call will do nothing, it assumes the node has already been added.
 * undo() just call deactivate() on all nodes, and following calls to redo() call activate()
 *
 * This class is used for many similar action such as add/duplicate/paste,etc...
 **/
class AddMultipleNodesCommand
    : public QUndoCommand
{
    Q_DECLARE_TR_FUNCTIONS(AddMultipleNodesCommand)

public:

    AddMultipleNodesCommand(NodeGraph* graph,
                            const NodesGuiList & nodes,
                            QUndoCommand *parent = 0);

    AddMultipleNodesCommand(NodeGraph* graph,
                            const NodeGuiPtr & node,
                            QUndoCommand* parent = 0);


    virtual ~AddMultipleNodesCommand();

    virtual void undo();
    virtual void redo();

    /**
     * @brief Marks this command as adding nodes made on behalf of `owner` just after it was
     * created: pushed right after the command that added `owner`, it merges into that command.
     **/
    void setCreatedFor(const NodeGuiPtr& owner);

    /**
     * @brief Marks this command as pushed by a creation that triggers its own autosave, so the
     * first redo does not trigger another.
     **/
    void setCreationAutoSaves();

    virtual int id() const;
    virtual bool mergeWith(const QUndoCommand* other);

private:

    std::list<NodeGuiWPtr> _nodes;
    NodeGraph* _graph;
    bool _firstRedoCalled;
    bool _isUndone;
    bool _creationAutoSaves;
    NodeGuiWPtr _createdFor;
};


class RemoveMultipleNodesCommand
    : public QUndoCommand
{
    Q_DECLARE_TR_FUNCTIONS(RemoveMultipleNodesCommand)

public:

    RemoveMultipleNodesCommand(NodeGraph* graph,
                               const NodesGuiList & nodes,
                               QUndoCommand *parent = 0);

    virtual ~RemoveMultipleNodesCommand();

    virtual void undo();
    virtual void redo();

private:
    struct NodeToRemove
    {
        ///This contains the output nodes whose input should be reconnected to this node afterwards.
        ///This list contains only nodes that are not part of the selection: we restore only the
        ///inputs of the outputs nodes of the graph that were not removed
        NodesWList outputsToRestore;
        NodeGuiWPtr node;
    };

    std::list<NodeToRemove> _nodes;
    NodeGraph* _graph;
    bool _isRedone;
    // The viewers whose A side a reroute took off a catalogue snapshot, with that snapshot.
    std::list<std::pair<NodeWPtr, std::string>> _replacedSnapshots;
};

class ConnectCommand
    : public QUndoCommand
{
    Q_DECLARE_TR_FUNCTIONS(ConnectCommand)

public:
    ConnectCommand(NodeGraph* graph,
                   Edge* edge,
                   const NodeGuiPtr &oldSrc,
                   const NodeGuiPtr & newSrc,
                   QUndoCommand *parent = 0);

    ConnectCommand(NodeGraph* graph,
                   const NodeGuiPtr& dst,
                   int inputNb,
                   const NodeGuiPtr& oldSrc,
                   const NodeGuiPtr& newSrc,
                   QUndoCommand* parent = 0);

    /**
     * @brief The viewer side (0 for A, 1 for B) whose catalogue snapshot a connection to a viewer
     * replaces with the live input, or -1 to leave both alone. 0 by default, as a connection
     * makes its input the A side.
     **/
    void setViewerSide(int side)
    {
        _viewerSide = side;
    }

    virtual void undo();
    virtual void redo();

    /**
     * @brief For a Viewer destination: the layer it shows once connected. Undo restores the
     * layer it shows now.
     **/
    void setViewerLayer(const std::string& layer);

protected:

    static void doConnect(const NodeGuiPtr &oldSrc,
                          const NodeGuiPtr & newSrc,
                          const NodeGuiPtr& dst,
                          int inputNb);
    void applyViewerLayer(const std::string& layer) const;

    NodeGuiWPtr _oldSrc, _newSrc;
    NodeGuiWPtr _dst;
    NodeGraph* _graph;
    int _inputNb;
    int _viewerSide;
    std::string _replacedSnapshot;
    bool _changesLayer = false;
    std::string _oldLayer, _newLayer;
};

/*
 * @brief Connects input inputNb of a network node to output newOutput of newSrc, or disconnects
 * it for a null newSrc, through NetworkNode::connectPort(), so that the input reads the chosen
 * output. Undo restores the source and output it had.
 */
class PortConnectCommand
    : public QUndoCommand {
    Q_DECLARE_TR_FUNCTIONS(PortConnectCommand)

public:
    PortConnectCommand(NodeGraph* graph,
                       const NodeGuiPtr& dst,
                       int inputNb,
                       const NodeGuiPtr& newSrc,
                       const std::string& newOutput,
                       QUndoCommand* parent = 0);

    virtual void undo() OVERRIDE;
    virtual void redo() OVERRIDE;

    int getInputNb() const
    {
        return _inputNb;
    }

private:
    void apply(const NodeGuiWPtr& src,
               const std::string& output);

    NodeGraph* _graph;
    NodeGuiWPtr _dst;
    int _inputNb;
    NodeGuiWPtr _oldSrc, _newSrc;
    std::string _oldOutput, _newOutput;
};

/*
 * @brief Connects attribute of a network node to output newOutput of newSrc, first showing the
 * attribute as a port when it is not one. Undo disconnects it, and hides it again when it was
 * hidden. setInput() moves the connection to another input of the node in place, leaving the
 * attribute shown, so that the command still undoes to the state from before it first connected.
 */
class PortPromoteConnectCommand
    : public QUndoCommand {
    Q_DECLARE_TR_FUNCTIONS(PortPromoteConnectCommand)

public:
    PortPromoteConnectCommand(NodeGraph* graph,
                              const NodeGuiPtr& dst,
                              const std::string& attribute,
                              const NodeGuiPtr& newSrc,
                              const std::string& newOutput,
                              QUndoCommand* parent = 0);

    virtual ~PortPromoteConnectCommand() OVERRIDE;

    virtual void undo() OVERRIDE;
    virtual void redo() OVERRIDE;

    /*
     * @brief Called while the command is done: moves the connection to input inputNb. Returns
     * false, leaving the connection where it was, when the node refuses it.
     */
    bool setInput(int inputNb);

private:
    NodeGraph* _graph;
    NodeGuiWPtr _dst;
    std::string _attribute;
    NodeGuiWPtr _newSrc;
    std::string _newOutput;
    // Null when the attribute already is a port.
    UndoCommandPtr _show;
    std::unique_ptr<PortConnectCommand> _connect;
};

/*
 * @brief Connects a fixed end, an output or an input of one node, to a port of another node, the
 * other side of the connection, through PortConnectCommand. An input that already has a source
 * gets it back on undo, and when setPort() moves the connection away. setPort() moves the
 * connection to another port of that node in place, so that the command still undoes to the state
 * from before it first connected.
 */
class PortWireCommand
    : public QUndoCommand {
    Q_DECLARE_TR_FUNCTIONS(PortWireCommand)

public:
    PortWireCommand(NodeGraph* graph,
                    const NodeGuiPtr& fixed,
                    const ConnectorHit& fixedEnd,
                    const NodeGuiPtr& other,
                    const ConnectorHit& port,
                    QUndoCommand* parent = 0);

    virtual ~PortWireCommand() OVERRIDE;

    virtual void undo() OVERRIDE;
    virtual void redo() OVERRIDE;

    /*
     * @brief Moves the connection to port. Returns false, leaving the connection where it was,
     * when the port is refused.
     */
    bool setPort(const ConnectorHit& port);

    const ConnectorHit& getPort() const
    {
        return _port;
    }

private:
    // Null once either node is gone.
    PortConnectCommand* makeConnect() const;

    NodeGraph* _graph;
    NodeGuiWPtr _fixed;
    ConnectorHit _fixedEnd;
    NodeGuiWPtr _other;
    ConnectorHit _port;
    std::unique_ptr<PortConnectCommand> _connect;
    bool _done;
};

/*
 * @brief Connects the output of source to input inputNb of dst through ConnectCommand. An input
 * that already has a source gets it back on undo, and when setInput() moves the connection away.
 * setInput() moves the connection to another input of dst in place, so that the command still
 * undoes to the state from before it first connected. A first connection dst refuses makes the
 * command obsolete.
 */
class ClassicWireCommand
    : public QUndoCommand {
    Q_DECLARE_TR_FUNCTIONS(ClassicWireCommand)

public:
    ClassicWireCommand(NodeGraph* graph,
                       const NodeGuiPtr& source,
                       const NodeGuiPtr& dst,
                       int inputNb,
                       QUndoCommand* parent = 0);

    virtual ~ClassicWireCommand() OVERRIDE;

    virtual void undo() OVERRIDE;
    virtual void redo() OVERRIDE;

    // Returns false, back on the input it held, when dst refuses inputNb.
    bool setInput(int inputNb);

private:
    NodeGraph* _graph;
    NodeGuiWPtr _source;
    NodeGuiWPtr _dst;
    int _inputNb;
    std::unique_ptr<ConnectCommand> _connect;
    bool _done;
};

/*
 * @brief Inserts an existing node (or an entry/exit pair, for a chain) in a stream.
 * The pipe's destination is reconnected to exitNode, and entryNode's entryInput is
 * reconnected to the pipe's old source. For a single node, leave entryNode/entryInput
 * at their defaults: entryNode is exitNode, and entryInput is looked up as the node's
 * preferred input when the command is (re)done.
 */
class InsertNodeCommand
    : public ConnectCommand
{
    Q_DECLARE_TR_FUNCTIONS(InsertNodeCommand)

public:
    InsertNodeCommand(NodeGraph* graph,
                      Edge* edge,
                      const NodeGuiPtr& exitNode,
                      const NodeGuiPtr& entryNode = NodeGuiPtr(),
                      int entryInput = -1,
                      QUndoCommand* parent = 0);

    virtual void undo();
    virtual void redo();

private:
    NodeGuiWPtr _entryNode;
    int _entryInput;
    // The entry input that redo() connected to the pipe's old source, or -1 if it made no such
    // connection. An index rather than the Edge*, which initializeInputs() can delete.
    int _connectedEntryInput;
};

/*
 * @brief Changes an input's source from oldSrc to newSrc, either of which may be null: a kiss
 * connects an unconnected input, a shake disconnects one. applyNow() makes the change while a node
 * drag is still under way; the first redo(), when the drag's command is pushed, then does nothing.
 */
class KissConnectCommand
    : public ConnectCommand {
    Q_DECLARE_TR_FUNCTIONS(KissConnectCommand)

public:
    KissConnectCommand(NodeGraph* graph,
                       Edge* edge,
                       const NodeGuiPtr& oldSrc,
                       const NodeGuiPtr& newSrc,
                       QUndoCommand* parent = 0);

    void applyNow();

    virtual void redo();

private:
    bool _firstRedoCalled;
};

/*
 * @brief Swaps node inputs between two recorded states. The "after" state is already
 * in place when the command is pushed, so the first redo does nothing.
 */
class ReconnectInputsCommand
    : public QUndoCommand {
    Q_DECLARE_TR_FUNCTIONS(ReconnectInputsCommand)

public:
    struct InputChange {
        NodeWPtr node;
        int inputNb;
        NodeWPtr before;
        NodeWPtr after;
    };

    ReconnectInputsCommand(NodeGraph* graph,
                           const std::vector<InputChange>& changes,
                           QUndoCommand* parent = 0);

    virtual void undo();
    virtual void redo();

private:
    void apply(bool toAfter);

    std::vector<InputChange> _changes;
    NodeGraph* _graph;
    bool _firstRedoCalled;
};

// Pushed on each mouse move of a resize; the moves of one drag fold into one undo step, see
// UndoGesture.
class ResizeBackdropCommand
    : public QUndoCommand,
      public UndoGestureMember {
    Q_DECLARE_TR_FUNCTIONS(ResizeBackdropCommand)

public:

    ResizeBackdropCommand(const NodeGuiPtr& bd,
                          int w,
                          int h,
                          QUndoCommand *parent = 0);
    virtual ~ResizeBackdropCommand();

    virtual void undo();
    virtual void redo();
    virtual int id() const
    {
        return kNodeGraphResizeNodeBackdropCommandCompressionID;
    }

    virtual bool mergeWith(const QUndoCommand *command);

private:
    NodeGuiWPtr _bd;
    int _w, _h;
    int _oldW, _oldH;
};

/**
 * @brief Unlinks every knob of each node from its link groups that are not permanent. Undo makes each knob
 * that was unlinked rejoin the groups it left.
 **/
class UnlinkMultipleNodesCommand
    : public QUndoCommand {
    Q_DECLARE_TR_FUNCTIONS(UnlinkMultipleNodesCommand)

public:
    UnlinkMultipleNodesCommand(NodeGraph* graph,
                               const NodesGuiList& nodes,
                               QUndoCommand* parent = 0);

    virtual ~UnlinkMultipleNodesCommand();

    virtual void undo();
    virtual void redo();

private:
    struct NodeToUnlink {
        NodeGuiWPtr node;
        std::vector<KnobIWPtr> unlinkedKnobs;
    };

    std::list<NodeToUnlink> _nodes;
    NodeGraph* _graph;
};

class RearrangeNodesCommand
    : public QUndoCommand
{
    Q_DECLARE_TR_FUNCTIONS(RearrangeNodesCommand)

public:

    struct NodeToRearrange
    {
        NodeGuiWPtr node;
        QPointF oldPos, newPos;
    };

    RearrangeNodesCommand(const NodesGuiList & nodes,
                          QUndoCommand *parent = 0);
    virtual void undo();
    virtual void redo();

private:

    std::list<NodeToRearrange> _nodes;
};

class DisableNodesCommand
    : public QUndoCommand
{
    Q_DECLARE_TR_FUNCTIONS(DisableNodesCommand)

public:

    DisableNodesCommand(const NodesGuiList & nodes,
                        QUndoCommand *parent = 0);
    virtual void undo();
    virtual void redo();

private:

    std::list<NodeGuiWPtr>_nodes;
};

class EnableNodesCommand
    : public QUndoCommand
{
    Q_DECLARE_TR_FUNCTIONS(EnableNodesCommand)

public:

    EnableNodesCommand(const NodesGuiList & nodes,
                       QUndoCommand *parent = 0);
    virtual void undo();
    virtual void redo();

private:

    std::list<NodeGuiWPtr>_nodes;
};

struct KnobLinkPartner;

class LoadNodePresetsCommand
    : public QUndoCommand
{
    Q_DECLARE_TR_FUNCTIONS(LoadNodePresetsCommand)

public:
    LoadNodePresetsCommand(const NodeGuiPtr& node,
                           const std::list<Serialization::NodeSerializationPtr>& serialization,
                           QUndoCommand* parent = 0);

    virtual ~LoadNodePresetsCommand();
    virtual void undo();
    virtual void redo();

private:

    void getListAsShared(const std::list<NodeWPtr>& original,
                         std::list<NodePtr>& shared) const;

    bool _firstRedoCalled;
    bool _isUndone;
    NodeGuiWPtr _node;
    std::list<NodeWPtr> _oldChildren, _newChildren; //< children if multi-instance
    std::list<Serialization::NodeSerializationPtr> _newSerializations, _oldSerialization;
    std::list<KnobIWPtr> _createdUserKnobs;
    // The node's two-way links before the preset, which the preset removes and undo links back.
    std::vector<KnobLinkPartner> _linkPartners;
};

class RenameNodeUndoRedoCommand
    : public QUndoCommand
{
    Q_DECLARE_TR_FUNCTIONS(RenameNodeUndoRedoCommand)

public:

    RenameNodeUndoRedoCommand(const NodeGuiPtr & node,
                              const QString& oldName,
                              const QString& newName);

    virtual ~RenameNodeUndoRedoCommand();
    virtual void undo();
    virtual void redo();

private:

    NodeGuiWPtr _node;
    QString _oldName, _newName;
    LinkAdoptions _adoptions;
};

/**
 * @brief Moves the template display flag of one node collection to a node, or clears it, so the set and
 * the clears on the other nodes undo together.
 **/
class TemplateDisplayUndoRedoCommand
    : public QUndoCommand {
    Q_DECLARE_TR_FUNCTIONS(TemplateDisplayUndoRedoCommand)

public:
    /**
     * @param newTemplate The node to flag, or null to leave the collection without a template node.
     * @param previous The nodes of the collection flagged before the command.
     **/
    TemplateDisplayUndoRedoCommand(const NodeCollectionPtr& group,
                                   const NodePtr& newTemplate,
                                   const NodesList& previous);

    virtual ~TemplateDisplayUndoRedoCommand();
    virtual void undo();
    virtual void redo();

private:
    NodeCollectionWPtr _group;
    NodeWPtr _newTemplate;
    std::list<NodeWPtr> _previous;
};

struct ExtractedOutput
{
    NodeGuiWPtr node;
    std::list<std::pair<int, NodeWPtr> > outputs;
};

struct ExtractedInput
{
    NodeGuiWPtr node;
    std::vector<NodeWPtr> inputs;
};

struct ExtractedTree
{
    ExtractedOutput output;
    std::list<ExtractedInput> inputs;
    std::list<NodeGuiWPtr> inbetweenNodes;
};


class ExtractNodeUndoRedoCommand
    : public QUndoCommand
{
    Q_DECLARE_TR_FUNCTIONS(ExtractNodeUndoRedoCommand)

public:

    ExtractNodeUndoRedoCommand(NodeGraph* graph,
                               const NodesGuiList & nodes);

    virtual ~ExtractNodeUndoRedoCommand();
    virtual void undo();
    virtual void redo();

private:


    NodeGraph* _graph;
    std::list<ExtractedTree> _trees;
};

class GroupFromSelectionCommand
    : public QUndoCommand
{
    Q_DECLARE_TR_FUNCTIONS(GroupFromSelectionCommand)

public:

    GroupFromSelectionCommand(NodeGraph* graph,
                              const NodesGuiList & nodes);

    virtual ~GroupFromSelectionCommand();

    virtual void undo();
    virtual void redo();

    // The group the last redo() made, null once undone.
    NodeGuiPtr getGroup() const
    {
        return _isRedone ? _group.lock() : NodeGuiPtr();
    }

private:

    NodeGraph* _graph;
    std::list<NodeGuiWPtr> _originalNodes;
    struct OutputLink
    {
        int inputIdx;
        NodeWPtr inputNode;
    };
    typedef std::multimap<NodeWPtr, OutputLink, std::owner_less<NodeWPtr>> OutputLinksMap;
    OutputLinksMap _outputLinks;
    // (original, copy): the copies hold the originals' IDs and origins while the command is done.
    std::list<std::pair<NodeWPtr, NodeWPtr>> _identityPairs;
    NodeGuiWPtr _group;
    bool _firstRedoCalled;
    bool _isRedone;
};

class InlineGroupCommand
    : public QUndoCommand
{
    Q_DECLARE_TR_FUNCTIONS(InlineGroupCommand)

public:

    InlineGroupCommand(NodeGraph* graph,
                       const NodesGuiList & nodes);

    virtual ~InlineGroupCommand();

    virtual void undo();
    virtual void redo();

private:

    typedef std::map<NodeGuiWPtr, int32_t, std::owner_less<NodeGuiWPtr>> NodeGuisMap;

    struct NodeToConnect
    {
        NodeGuiWPtr input;
        NodeGuisMap outputs;
    };

    struct InlinedGroup
    {
        NodeGuiWPtr group;
        std::list<NodeGuiWPtr> inlinedNodes;
        std::map<int, NodeToConnect> connections;
    };

    NodeGraph* _graph;
    std::list<InlinedGroup> _groupNodes;
    // (original, copy): the copies hold the originals' IDs and origins while the command is done.
    std::list<std::pair<NodeWPtr, NodeWPtr>> _identityPairs;
    bool _firstRedoCalled;
};

/**
 * @brief Locks a viewer input to a node, or unlocks it when no source is given. Locking also
 * pipes the input from that node and shows it as input A; unlocking changes nothing else.
 **/
class ViewerInputLockCommand
    : public QUndoCommand {
    Q_DECLARE_TR_FUNCTIONS(ViewerInputLockCommand)

public:
    /**
     * @brief Locks slot of viewer, a node with ViewerInputLocksI, to source, piping source to it
     * and showing it; a null source unlocks it.
     **/
    ViewerInputLockCommand(NodeGraph* graph,
                           const NodeGuiPtr& viewer,
                           int slot,
                           const NodeGuiPtr& source,
                           QUndoCommand* parent = 0);

    virtual void undo();
    virtual void redo();

    /**
     * @brief The node the lock unpipes from the viewer input, if any.
     **/
    NodeGuiPtr replacedSource() const;

private:
    void setLock(const std::string& name);

    NodeGuiWPtr _viewer;
    NodeGuiWPtr _replaced;
    int _inputNb;
    bool _locking;
    std::string _oldLock, _newLock;
    int _oldActiveA, _oldActiveB;
    std::string _oldSnapshots[2];
    int _oldShown;
    std::vector<std::string> _oldPorts, _newPorts; //< of a viewer whose inputs are ports
};

/**
 * @brief Pipes a Curve Viewer's input number from a node, showing its port first when it is
 * hidden, and shows that input.
 **/
class CurveViewerShowInputCommand
    : public QUndoCommand {
    Q_DECLARE_TR_FUNCTIONS(CurveViewerShowInputCommand)

public:
    CurveViewerShowInputCommand(NodeGraph* graph,
                                const NodeGuiPtr& viewer,
                                int number,
                                const NodeGuiPtr& source,
                                QUndoCommand* parent = 0);

    virtual void undo();
    virtual void redo();

    /**
     * @brief The node the command unpipes from the input, if any.
     **/
    NodeGuiPtr replacedSource() const;

private:
    NodeGuiWPtr _viewer;
    NodeGuiWPtr _replaced;
    int _number;
    int _oldShown;
    std::vector<std::string> _oldPorts, _newPorts;
};

/**
 * @brief A batch of graph operations applied to the open project as one undo step. Redo applies
 * the forward operations and undo the inverse ones, both through applyGraphOps(); the nodes' GUIs
 * come and go with the nodes the operations create and remove.
 **/
class ApplyGraphOpsCommand
    : public QUndoCommand {
    Q_DECLARE_TR_FUNCTIONS(ApplyGraphOpsCommand)

public:
    /**
     * @brief forward turns the project as it is when the command is first redone into the one
     * inverse turns back.
     **/
    ApplyGraphOpsCommand(NodeGraph* graph,
                         const ProjectPtr& project,
                         const std::vector<Serialization::GraphOp>& forward,
                         const std::vector<Serialization::GraphOp>& inverse,
                         const QString& text,
                         QUndoCommand* parent = 0);

    virtual ~ApplyGraphOpsCommand();

    virtual void undo();
    virtual void redo();

    /**
     * @brief Applies ops to the project now, all or nothing, and records the change on the node
     * graph's undo stack without applying it again. Returns one result per operation, as
     * applyGraphOps() does. Nothing is recorded when the operations change nothing or one fails.
     **/
    static std::vector<Serialization::OpResult> applyAndPush(NodeGraph* graph,
                                                             const ProjectPtr& project,
                                                             const std::vector<Serialization::GraphOp>& ops,
                                                             const QString& text);

    /**
     * @brief applyAndPush() as the applier ProjectMerge::updateFromTemplate() takes.
     **/
    static ProjectMerge::OpApplier makeApplier(NodeGraph* graph,
                                               const ProjectPtr& project,
                                               const QString& text);

    /**
     * @brief applyAndPush(), recording the change as a child of parent instead of pushing it.
     **/
    static std::vector<Serialization::OpResult> applyAndRecord(NodeGraph* graph,
                                                               const ProjectPtr& project,
                                                               const std::vector<Serialization::GraphOp>& ops,
                                                               const QString& text,
                                                               QUndoCommand* parent);

    /**
     * @brief Records the change from before to after, project snapshots taken around an edit already
     * made, as a child of parent. Returns false, recording nothing, when they do not differ.
     **/
    static bool recordChange(NodeGraph* graph,
                             const ProjectPtr& project,
                             const Serialization::ProjectSerialization& before,
                             const Serialization::ProjectSerialization& after,
                             const QString& text,
                             QUndoCommand* parent);

private:
    static ApplyGraphOpsCommand* makeCommand(NodeGraph* graph,
                                             const ProjectPtr& project,
                                             const Serialization::ProjectSerialization& before,
                                             const Serialization::ProjectSerialization& after,
                                             const QString& text,
                                             QUndoCommand* parent);

    void apply(const std::vector<Serialization::GraphOp>& ops);

    // The graph may be a group's, which the operations themselves can delete.
    Gui* _gui;
    QPointer<NodeGraph> _graph;
    ProjectWPtr _project;
    std::vector<Serialization::GraphOp> _forward;
    std::vector<Serialization::GraphOp> _inverse;
    bool _firstRedoCalled;
};

NATRON_NAMESPACE_EXIT

#endif // NODEGRAPHUNDOREDO_H
