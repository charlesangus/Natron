# CurveNetViewer

Tolerance: none recorded.

Curve Viewer picks what the Curve Editor shows of the curve network that holds it: the curves connected to its shown input. It has no output, so it changes nothing the network passes on; the network's result is still what its Output node reads.

It has ten inputs, **Input 1** to **Input 10**. The node starts with Input 1; the others are revealed through Show Port. Each input reads a whole node rather than one of its outputs, so the Output node can be viewed too.

Every curve network holds exactly one Curve Viewer. It is made with the network, Input 1 reading the Output node, and it cannot be deleted; a second one cannot be created or pasted, and it is not offered in the network's toolbar or Tab menu. Its pipes are drawn only while it is selected (the Node page's Hide Inputs is on by default).

The node's label reads "Viewing: " and the label of the node the shown input reads, followed by a "Locked input N to <node>" line for each locked input.

## Controls

**Shown Input** is the input whose curves the Curve Editor shows, from 1 to 10. The default is 1. It cannot be animated.

## Keys

In the network's node graph, the number keys 1 to 9 and 0 show inputs 1 to 10. With one node selected, the key connects that node to the input first, revealing the input when it is hidden. In the Curve Editor, the same keys show inputs of the Curve Viewer in the network whose rows are selected, or of the only network that holds one. The keys are the ones that connect the image viewer's inputs, and are changed with them.

As on the image viewer, Alt with a number key locks that input to the selected node: the input reads the node, and the number key then shows that node whichever node is selected, in the node graph and in the Curve Editor. Alt+Shift with the number key unlocks it. Locking and unlocking are undoable, and a lock to a node that is deleted is cleared.

## How the value is worked out

The Curve Editor reads the curves of the node connected to the shown input, as the network last cooked them. Showing an input that is not connected shows no curves. Changing the shown input frames its curves.

## Errors

None of its own.
