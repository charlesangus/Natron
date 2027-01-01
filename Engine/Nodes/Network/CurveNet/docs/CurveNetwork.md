# CurveNetwork

Tolerance: none recorded.

A curve network makes curves: named lists of numbers that change over time. Inside it you wire up generator nodes, and the curves you connect to the Output node become the curves the network offers to the rest of the project. A curve network has no image input, and it holds curve nodes only (plus Backdrop and Dot).

A new network starts with one **Output** node. A network can make as many curves as you like. The Output node cannot be deleted or duplicated, and a network has just one.

## What the nodes do

Constant, Wave and Noise make curves. Fetch Knob reads the values of parameters elsewhere in the project and turns them into curves. Image Sample, Shape, Track, Camera and Geometry turn images, shapes, tracks, scene cameras and geometry points into curves, and Project turns 3D points into screen positions through a camera. Each generator has an optional input; when it is connected, the generated curves are added to the curves of the same name coming in, and the other curves pass through unchanged.

Every node in a network cooks the same set of samples: one value per curve for every sample frame in its range. See the pages for the individual nodes for their controls.

## Output

**In** is the only connection on the Output node. The curves connected to it are the curves the network makes available outside. With nothing connected, the network has no curves. The Output node has no controls of its own.

## Cooking

The network cooks in the background after every edit, whether or not anything is showing its curves. Render threads never cook it: they read the result of the last cook, so a render started right after an edit may still see the previous values until the new cook finishes. If a cook fails, the previous result stays in use. Cancelling a node's cook from the Progress panel stops it until that node changes: an edit to it, or to anything it reads or depends on, inside the network or outside it. An edit to another node of the network does not clear it. It also clears once nothing uses the node's curves any more. Until then, renders that read the curves it feeds fail with an error naming the cancelled node.

## Errors

When a node that the Output reads from has an error, it is shown on the network node as the inner node's name followed by the error. Fetch Knob nodes that would form a cycle are refused; see the Fetch Knob page for the messages.

## Controls

The network node itself has no controls of its own beyond the usual node controls.
