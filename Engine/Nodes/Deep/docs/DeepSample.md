# DeepSample

Tolerance: none recorded.

## Behaviour

DeepSample passes a deep image through unchanged and lists, in its settings panel, every sample
the Source holds at one pixel on the current frame. Nothing downstream re-renders when its
controls change.

**Position** is the point whose pixel is listed, in canonical coordinates. It can be set three
ways:

- type the X and Y values into the knob;
- drag its handle in a viewer while the settings panel is open;
- turn on the picker button beside the knob, then Ctrl + click a viewer.

The **Samples** table starts with a status line: the number of samples ("0 samples" for a pixel
that holds none), or why there is nothing to list. No Source connected, a Source that is not a
deep image, and a position outside the Source's data each say so. Below it, one row per sample
gives Z and ZBack, then A, R, G and B when they are present and selected, then the other selected
channels.

The rows are the samples exactly as the Source stores them: in stored order, not sorted, not
merged and with overlapping samples left as they are. Values are shown to full float precision.

**Accumulate** sorts the rows front to back by Z, then ZBack, and shows on each row the
composite of that sample over every sample in front of it, each channel added after being
multiplied by one minus the alpha in front. Without an A channel nothing is occluded and every
row is the running sum. Overlapping samples are composited whole, one over the other, without
being split where their depth ranges overlap. DeepToImage splits them first, so where volumes
overlap the last row can differ from DeepToImage's result for that pixel.

**Channels** chooses the layers and channels listed. All channels are listed by default. Z and
ZBack are always listed.

Right-click the table for **Copy**, which puts the selected cells on the clipboard, one line per
row and separated by tabs, and **Copy All**, which copies the header and every row the same way.
From Python, the Samples knob's text holds the whole table: the status line, then the header and
the rows, tab-separated.

## When the values update

The table is read only while the node's settings panel is open, and opening the panel reads it.
It then follows the timeline, Position, Accumulate, Channels and any change upstream. Reads run
in the background, so the interface never waits for them: when a new read is asked for before
the last one finishes, the older one is cancelled and only the newest result is shown. During
playback the table shows the newest frame whose read finished.

The table is not saved with the project.
