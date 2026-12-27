# M1126 - Python Display Minimum On Native Knobs

**Status:** stub (follow-up from M1084 - Material Node Viewing)

**Goal:** `DoubleParam.setDisplayMinimum` (and any sibling setter with the same pattern) works on native, non-user knobs, as `setDisplayMaximum` already does.

**Context:** In `Engine/PyParameter.cpp`, `setDisplayMinimum` silently does nothing unless the knob is a user knob, while `setDisplayMaximum` applies; the user-knob checks look swapped against their unchecked counterparts. Found while a GUI script tried to give a MaterialX `amplitude` knob a slider. Check every min/max/display setter pair for the same mismatch and add a test.
