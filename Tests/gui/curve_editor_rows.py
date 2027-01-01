"""The curve editor's rows of a node's curves, for the curve GUI scripts.

A node inside a Curve Network has no rows of its own: the network's row shows the curves of the
node its Curve Viewer shows. So the helpers read a node inside a network off the network's row, and
only while the network views it; view() makes it do so.

Rows are read as model indexes, which are values. A QTreeWidgetItem's wrapper is deleted with its
parent item's, so one that a helper returns is already dead.
"""
import NatronEngine
from PySide6.QtCore import QItemSelectionModel, QModelIndex
from PySide6.QtWidgets import QApplication, QTreeWidget

import guitest as gt

CURVE_NETWORK_ID = "CurveNetwork"
CURVE_OUTPUT_ID = "curve_Output"
CURVE_VIEWER_ID = "curve_Viewer"
SHOWN_INPUT_PARAM = "shownInput"

_keepalive = []


def _curve_networks(group):
    found = []
    for child in group.getChildren():
        if child.getPluginID() == CURVE_NETWORK_ID:
            found.append(child)
        found.extend(_curve_networks(child))
    return found


def network_of(node):
    """The Curve Network node is inside, None for a node outside one."""
    app = NatronEngine.natron.getActiveInstance()
    node_id = node.getNodeId()
    for network in _curve_networks(app):
        child = network.getNode(node.getScriptName())
        if child is not None and child.getNodeId() == node_id:
            return network
    return None


def viewer_of(network):
    """The network's Curve Viewer, None when it has none."""
    found = [child for child in network.getChildren() if child.getPluginID() == CURVE_VIEWER_ID]
    return found[0] if found else None


def _viewer_input_index(viewer, number):
    port = "input%d" % number
    for i in range(viewer.getMaxInputCount()):
        if viewer.getInputLabel(i) == port:
            return i
    return -1


def viewed_node(network):
    """The node the network's Curve Viewer shows, None when its shown input reads nothing."""
    viewer = viewer_of(network)
    if viewer is None:
        return None
    index = _viewer_input_index(viewer, int(viewer.getParam(SHOWN_INPUT_PARAM).getValue()))
    return viewer.getInput(index) if index >= 0 else None


def viewed_name(network):
    """The script name of the node network's Curve Viewer shows; empty when it shows none."""
    node = viewed_node(network)
    return node.getScriptName() if node is not None else ""


def is_viewed(network, node):
    viewed = viewed_node(network)
    return viewed is not None and viewed.getNodeId() == node.getNodeId()


def view(node):
    """Connects the node to input 1 of the Curve Viewer of the network it is in and shows that
    input. Returns whether the network views it."""
    network = network_of(node)
    viewer = viewer_of(network) if network is not None else None
    if viewer is None:
        return False
    if not is_viewed(network, node):
        index = _viewer_input_index(viewer, 1)
        if index < 0 and viewer.showPort("input1"):
            index = _viewer_input_index(viewer, 1)
        if index < 0:
            return False
        current = viewer.getInput(index)
        if current is None or current.getNodeId() != node.getNodeId():
            if current is not None:
                viewer.disconnectInput(index)
            if not viewer.connectInput(index, node):
                return False
        viewer.getParam(SHOWN_INPUT_PARAM).setValue(1)
    QApplication.processEvents()
    return is_viewed(network, node)


def _tree_and_model():
    """Found again on every call: a wrapper held across a yield is marked deleted, and a child
    wrapper dies with its parent's, so the editor's and the tree's are held."""
    editors = gt.widgets_of("CurveEditor")
    trees = editors[0].findChildren(QTreeWidget) if editors else []
    if not trees:
        return None, None
    model = trees[0].model()
    _keepalive[:] = [editors[0], trees[0], model]
    return trees[0], model


def _children(model, parent):
    return [model.index(row, 0, parent) for row in range(model.rowCount(parent))]


def _text(index):
    return str(index.data() or "")


def _curves_index(model, node):
    """The Curves row under the node's row, None when there is none. A node inside a network has
    the network's while the network's Curve Viewer shows it, and none otherwise."""
    if model is None:
        return None
    network = network_of(node)
    if network is not None:
        if not is_viewed(network, node):
            return None
        node = network
    label = node.getLabel()
    for top in _children(model, QModelIndex()):
        if _text(top) != label:
            continue
        for child in _children(model, top):
            if _text(child).startswith("Curves"):
                return child
    return None


def has_curves(node):
    return _curves_index(_tree_and_model()[1], node) is not None


def curves_text(node):
    """The text of the Curves row, empty when there is none."""
    index = _curves_index(_tree_and_model()[1], node)
    return _text(index) if index is not None else ""


def curve_rows(node):
    """The names under the Curves row, None when there is no such row."""
    _tree, model = _tree_and_model()
    index = _curves_index(model, node)
    if index is None:
        return None
    return [_text(row) for row in _children(model, index)]


def _row(model, node, name):
    index = _curves_index(model, node)
    rows = _children(model, index) if index is not None else []
    return next((row for row in rows if _text(row) == name), None)


def is_row_selected(node, name):
    tree, model = _tree_and_model()
    row = _row(model, node, name)
    return row is not None and tree.selectionModel().isSelected(row)


def any_row_selected():
    """Whether any row of the curve editor is selected."""
    tree, _model = _tree_and_model()
    return tree is not None and tree.selectionModel().hasSelection()


def selected_curve_names():
    """The names of the selected rows under every Curves row."""
    tree, _model = _tree_and_model()
    if tree is None:
        return []
    return [_text(index) for index in tree.selectionModel().selectedIndexes()
            if index.column() == 0 and index.parent().isValid() and _text(index.parent()).startswith("Curves")]


def select_row(node, name):
    """Makes the curve's row the only selected one. Returns whether it is."""
    tree, model = _tree_and_model()
    row = _row(model, node, name)
    if row is None:
        return False
    tree.expand(row.parent())
    tree.selectionModel().setCurrentIndex(
        row, QItemSelectionModel.SelectionFlag.ClearAndSelect | QItemSelectionModel.SelectionFlag.Rows)
    QApplication.processEvents()
    return is_row_selected(node, name)
