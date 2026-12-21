# ChannelNetwork

Tolerance: none recorded.

A channel network makes channels: named lists of numbers that change over time. Inside it you wire up generator nodes, and the channels you connect to the Output node become the channels the network offers to the rest of the project. A channel network has no image input, and it holds channel nodes only (plus Backdrop and Dot).

A new network starts with one **Output** node. A network can make as many channels as you like. The Output node cannot be deleted or duplicated, and a network has just one.

## What the nodes do

Constant, Wave and Noise make channels. Fetch Knob reads the values of parameters elsewhere in the project and turns them into channels. Each generator has an optional input; when it is connected, the generated channels are added to the channels of the same name coming in, and the other channels pass through unchanged.

Every node in a network cooks the same set of samples: one value per channel for every sample frame in its range. See the pages for the individual nodes for their controls.

## Output

**In** is the only connection on the Output node. The channels connected to it are the channels the network makes available outside. With nothing connected, the network has no channels. The Output node has no controls of its own.

## Cooking

The network cooks in the background after every edit, whether or not anything is showing its channels. Render threads never cook it: they read the result of the last cook, so a render started right after an edit may still see the previous values until the new cook finishes. If a cook fails or is cancelled, the previous result stays in use.

## Errors

When a node that the Output reads from has an error, it is shown on the network node as the inner node's name followed by the error. Fetch Knob nodes that would form a cycle are refused; see the Fetch Knob page for the messages.

## Controls

The network node itself has no controls of its own beyond the usual node controls.
