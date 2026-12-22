"""The curve editor's rows of a node's curves, for the curve GUI scripts.

Rows are read as model indexes, which are values. A QTreeWidgetItem's wrapper is deleted with its
parent item's, so one that a helper returns is already dead.
"""
from PySide6.QtCore import QItemSelectionModel, QModelIndex
from PySide6.QtWidgets import QApplication, QTreeWidget

import guitest as gt

_keepalive = []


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
    """The Curves row under the node's row, None when there is none."""
    if model is None:
        return None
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
