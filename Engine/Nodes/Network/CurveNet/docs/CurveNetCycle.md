# CurveNetCycle

Tolerance: none recorded.

Cycle repeats curves before and after themselves. One cycle runs from a curve's first sample to its last, and two cycles in a row share that sample, so a cycle lasts one sample step less than the curve, as with the Cycle and Mirror extend modes. The output is longer by the cycles added and keeps the input's sample rate.

The **in** input takes a set of curves. The curves that match Scope are cycled; the others pass through. A curve with fewer than two samples has no cycle and passes through as it is.

## Controls

**Scope** picks the curves to cycle by name: names separated by spaces, where `*` matches any run of characters and `?` any one character. The default `*` matches every curve.

**Cycles Before** is how many cycles are added before each curve, and **Cycles After** how many after. Both default to 0 and may be fractional: a fraction adds that part of a cycle, rounded to whole samples.

**Mirror Cycles** plays every other cycle backwards, so neighbouring cycles meet without a jump. The input curve itself always plays forwards, so the cycles just before and after it are the backward ones. It is off by default.

**Blend Start To End** joins the end of every cycle smoothly to the start of the next over Region. It is off by default. The cycles are blended as if they carried on forever on both sides, so the ends of the output are blended too: with whole numbers of cycles, its first and last samples lie on the same point of the loop, and it repeats without a jump. Blend Method, Shape, Region and Bias apply only when it is on.

**Blend Method** is where the blend goes:

- Preserve Length (the default) blends the last Region of each cycle into the start of the next. The cycles keep their length.
- Overlap Sequences starts each cycle Region early and blends the two cycles where they overlap. Each cycle is shorter by Region.
- Insert Blend Region adds Region of new samples between two cycles and blends across them. Each cycle is longer by Region.

**Shape** is how the blend moves from one cycle to the next:

- Linear (the default) mixes the two at an even pace.
- Ease In starts slowly and Ease Out ends slowly.
- Ease In Ease Out does both, which keeps the slope as well as the value smooth at both ends of the blend.
- Cubic replaces the blend with a smooth curve that leaves one cycle and arrives at the next with their slopes, ignoring the samples in between.
- Add keeps the end of the cycle as it is and adds the jump to the next cycle in a straight ramp.

**Region** is how long each blend lasts, in Units. It is at most a cycle, or half a cycle with Overlap Sequences; longer values are cut to that. The default 0 blends nothing.

**Bias** moves the blend towards the next cycle (above 0) or the cycle it leaves (below 0), from -1 to 1. The default is 0.

**Step** offsets each cycle so that it starts where the one before it ends, so a curve that rises over a cycle keeps rising with every cycle. It is off by default. Mirrored cycles already meet, so Step changes nothing with Mirror Cycles on.

**Step Scope** picks, by name in the same way as Scope, the curves Step applies to. The other cycled curves repeat without an offset. The default `*` matches every curve.

**Units** is the unit of Region: Seconds (the default), Frames or Samples, a sample being one step of each curve at its own sample rate. Changing it converts nothing.

None of the controls can be animated.

## How the value is worked out

Call the curve's samples x, its last index L, and the distance between the starts of two cycles the period: L, or L minus Region with Overlap Sequences, or L plus Region with Insert Blend Region, Region being rounded to whole samples. The output starts Cycles Before periods, rounded to whole samples, before the first sample of the input, and ends one period plus Cycles After periods after it.

Cycle 0 is the input curve, cycle 1 the one after it and cycle -1 the one before. Cycle c plays x forwards, or backwards when Mirror Cycles is on and c is odd. With Step, cycle c is offset by c times the last sample minus the first. Without a blend, the cycles before the input stop one sample short of the next cycle and those after it start one sample in, so the input's own samples are kept exactly.

With a blend, each pair of cycles meets over Region plus one samples. The blend starts on the earlier cycle's own value and ends on the later cycle's own value. Where it reaches past the end of a cycle, as Insert Blend Region does, or before the start of the next, the cycle carries on along the slope of its end samples. Bias bends the blend's position u, from 0 to 1, to u + Bias u (1 - u) before the shape is applied.

## Errors

"Cycles Before and Cycles After must be numbers of at least 0", "Region must be a number of at least 0 and Bias a number", "Region is too long on the curve ..." and "The cycles of the curve ... are too long".

## Curve controls

**Interpolation**, **Extend Left**, **Extend Right**, **Use Default Value** and **Default Value** are on the Curve page. Interpolation, Extend Left and Extend Right default to From Input, which keeps each input curve's own; any other choice replaces it on the cycled curves. **Use Default Value** gives the cycled curves **Default Value** as their default value instead of the input's. Curves outside Scope pass through as they are.

## Export

**Export** and **Export Prefix** are on the Curve page. With **Export** on, the curves this node outputs drive parameters of the node **Export Prefix** names: each curve drives the dimension it is named for, the way a Fetch Knob path names it, so a curve named translate_x drives translate.x. **Export Prefix** is a node path found as the node part of a Fetch Knob path is: beside this node first, then in each group around it, or in the project only when it starts with app. Renaming that node or a group around it updates the path, unless **Export Prefix** is linked or has an expression; while it names no node it is left as written. Pasting or duplicating this node together with that node makes the copy name the pasted node; a clone keeps naming the original. A curve whose name matches no parameter of that node is listed in a warning on this node. A driven parameter cannot be edited while it is driven; turn **Export** off and its own value comes back. Neither knob makes the node cook again. For conflicts, cycles and deleting, see the Export node.

**Export Mode** is on the Curve page beside **Export**. At Replace, the default, each driven parameter takes its curve's value; at Add, the curve's value is added to the parameter's own value, so its own keys and edits show through.
