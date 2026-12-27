# M1149 - Node Label Font Size In Points

Stub. Found while fixing M1133 - Anchor UAT Round 2 Fixes (2026-12-27): the Node tab label's size knob writes `<font size="N">` into the label HTML, and Qt reads that as an HTML size step, not points. Size 6 (the default) draws at about 12pt and anything above 6 draws at 2.4 times the font, so the knob's numbers don't match what is drawn. M1133 strips the size attribute for anchors only (`Gui/NodeGui.cpp`), drawing the title from the text item's point size.

Goal: the label size knob means points for every node, in the panel and in the graph, with one code path (anchors included), and bundled PyPlugs that hard-code size 6 updated so their labels look as intended. No backward compatibility shims.
