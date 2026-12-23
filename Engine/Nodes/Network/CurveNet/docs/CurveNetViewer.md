# CurveNetViewer

Tolerance: none recorded.

Curve Viewer picks what the Curve Editor shows of the curve network that holds it: the curves connected to its shown input. It has no output, so it changes nothing the network passes on; the network's result is still what its Output node reads.

It has ten inputs, **Input 1** to **Input 10**. The node starts with Input 1; the others are revealed through Show Port.

While a network holds a Curve Viewer, the Curve Editor shows its shown input instead of the node with the Viewed flag. With more than one, the first one created is used. Deleting or disabling it hands the Curve Editor back to the Viewed flag.

## Controls

**Shown Input** is the input whose curves the Curve Editor shows, from 1 to 10. The default is 1. It cannot be animated.

## Keys

In the network's node graph, the number keys 1 to 9 and 0 show inputs 1 to 10. With one node selected, the key connects that node to the input first, revealing the input when it is hidden. In the Curve Editor, the same keys show inputs of the Curve Viewer in the network whose rows are selected, or of the only network that holds one. The keys are the ones that connect the image viewer's inputs, and are changed with them.

## How the value is worked out

The Curve Editor reads the curves of the node connected to the shown input, as the network last cooked them. Showing an input that is not connected shows no curves. Changing the shown input frames its curves.

## Errors

None of its own.
