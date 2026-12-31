# Curve link lines: groups and parallel lines (user, 2026-12-31)

From F32 - Curve Networks round-2 UAT.

- A curve network driving a node inside a Group draws its purple line to the Group node in the innermost graph holding both ends; nothing is drawn inside the Group, matching expression links.
- Several relation kinds between one pair of nodes (expression, knob link, linked nodes, curve export) draw as parallel lines, each in its own style, centred on the original path; a single relation keeps today's line.
- A knob reading a curve through `curveNet()` draws an expression-style line to the network, in its own parallel slot.
- Follow / Follow Layer / Reduce section headers are plain knob labels, not separators.
