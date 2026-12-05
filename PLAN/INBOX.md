## Pending


### 2026-12-05T23:00:00Z — info
- refs: M508
- Re-filed by /cat-plan from a 20:30 change-request ("Dope Sheet Adds Roto Shapes Incrementally"), which duplicates M508 - Incremental Roto Dope Sheet Rows. An extra repro for its gate: M766 - Roto Overlay Draw Speed's GUI test, building 500 shapes with the Roto's settings panel open, saw `DopeSheet::onCurveContextItemsChanged` (`Gui/DopeSheet.cpp` ~1350) call `DSNode::rebuildItemRows` (~2310–2409) per new shape, deleting and recreating every row and reconnecting signals, with a cleanup loop searching the full row list per entry: at least quadratic, about 381 squares in 10 minutes under Xvfb. Useful check: adding the 500th shape to a 499-shape Roto with its panel open costs about the same as adding the first.
