# CurveNetMerge

Tolerance: none recorded.

Merge puts the curves of all its inputs into one set. The curves come in input order: those of **in** first, in their order, then those of **in1**, and so on.

It has eight inputs, **in** and **in1** to **in7**. The node starts with in and in1; the others are revealed through Show Port, and an input takes its place by its port name, whatever the order the ports were shown in.

## Controls

**Duplicates** is what happens to curves of different inputs that share a name. Make Unique Names (the default) keeps them all: the first keeps its name and each later one has the smallest number from 1 appended that gives a name no input curve and no earlier output curve has, so a second tx becomes tx1. Keep First keeps only the first curve of each name, Keep Last only the last, each in its own place. Override Existing keeps the in input's curves in their order, each replaced by the last curve of the same name in any input, and drops names in does not have.

**Align** is the frame range the curves are read over, which every output curve then spans. Extend To Min Max (the default) runs from the earliest start to the latest end and reads each curve where it is, through its extend modes outside its samples. Stretch To Min Max stretches each curve over that range. Shift To Minimum and Shift To Maximum move every curve to start at the earliest start, or end at the latest end, over the length of the longest curve. Shift To First Interval, Trim To First Interval and Stretch To First Interval use the first curve's range, moving each curve to start there, reading it where it is or stretching it onto it. Trim To Smallest Interval and Stretch To Smallest Interval use the latest start to the earliest end; curves that do not overlap are an error.

**Rate Match** is the sample rate the curves are read at when their rates differ: First Input (the default) takes the first curve's, Maximum the highest, Minimum the lowest, and Error refuses different rates.

None of the controls can be animated.

## How the value is worked out

The kept curves are aligned together: one frame range and one sample rate are found for all of them, and each output curve holds its source curve read at every sample of that frame, with the source's own interpolation and extend modes. A curve that already sits on that frame is copied exactly. Each keeps its other settings.

## Errors

With Rate Match Error, curves of different rates are an error naming both curves and rates. With a Smallest Interval choice, curves that do not overlap are an error. A range holding too many samples is an error.

## Curve controls

**Interpolation**, **Extend Left**, **Extend Right**, **Use Default Value** and **Default Value** are on the Curve page. Interpolation, Extend Left and Extend Right default to From Input, which keeps each input curve's own; any other choice replaces it on every output curve. **Use Default Value** gives every output curve **Default Value** as its default value instead of the input's.
