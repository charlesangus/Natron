# CurveNetResample

Tolerance: none recorded.

Resample makes the samples of curves anew at a new sample rate, over a new interval, or both. Whatever the method, the whole of each input curve fills the whole of the output curve.

The **in** input takes a set of curves. The curves that match Scope are resampled; the others pass through.

## Controls

**Scope** picks the curves to resample by name: names separated by spaces, where `*` matches any run of characters and `?` any one character. The default `*` matches every curve.

**Method** is what changes:

- Same Rate New Interval keeps the sample rate and fits each curve into the interval from Start to End, as Stretch does.
- New Rate Same Time Range (the default) changes the sample rate to Sample Rate and keeps the time from the first sample to the last.
- New Rate Same Index Range changes the sample rate and keeps the samples as they are, so the curve covers a different time.
- New Rate New Interval changes the sample rate and fits each curve into the interval from Start to End.

**Sample Rate** is the new number of samples per second, for the New Rate methods. It must be above 0, and the default is 24.

**Unit Values** is how Start and End are measured, for the New Interval methods: Absolute takes them as times from frame 0, and Relative To Start End (the default) measures Start from each curve's first sample and End from its last, so that 0 and 0 keep the whole curve.

**Start** is the start of the new interval, in Units, for the New Interval methods. The default is 0.

**End** is the end of the new interval, in Units, for the New Interval methods. The default is 0.

**Resample Method** is how the new samples are made from the old ones:

- No Interpolation takes the nearest old sample.
- Linear (the default) draws a straight line between the two old samples around each new one. Where there are fewer new samples than old, each new sample is the mean of that line over the stretch of old samples it stands for.
- Cubic draws a smooth cubic through the four old samples around each new one. It is smoother than Linear but can overshoot sharp changes.
- Pulse Preserve is Linear, except that a pulse, a value other than 0 whose neighbours are 0, keeps its height and stays one sample wide. Where two pulses land on the same new sample, the larger one wins.
- Constant Area keeps the area under the curve over time: each new sample adds up the old samples it covers, scaled by the new sample rate over the old one.

**Correct For Cycles** treats the values as wrapping every Cycle Length, such as angles, and resamples them the shortest way round: halfway from 350 to 10 degrees is 0 (or 360), not 180. It is off by default.

**Cycle Length** is the range of values after which they wrap, 360 for angles in degrees, when Correct For Cycles is on. It is a range of values, not a time, and must be above 0. The default is 360.

**Units** is the unit of Start and End: Seconds (the default), Frames or Samples, a sample being one step of each curve at its own sample rate. Changing it converts nothing.

None of the controls can be animated.

## How the value is worked out

Same Rate New Interval rounds Start and End to the nearest sample of the curve, i and j; the curve starts at sample i and has j - i + 1 samples. New Rate New Interval rounds them to the nearest step of Sample Rate counted from the curve's first sample, and the curve starts at the first. New Rate Same Time Range makes round((n - 1) * Sample Rate / rate) + 1 samples from a curve of n samples at rate, with the same start, and New Rate Same Index Range keeps n samples and the start.

The whole of the input curve is spread over the new samples: except with Constant Area, the first new sample sits on the first old one and the last on the last. With Constant Area each old sample covers one step, from half a step before it to half a step after, the new samples cover the same extent in equal steps, and each is the sum of the old ones it covers, weighted by how much of each it covers; with a new rate, the sums are then scaled by the new rate over the old. A curve whose sample count does not change keeps its samples exactly, scaled only by Constant Area's change of rate.

With Correct For Cycles the curve is first unwrapped, each step from one sample to the next taking the shortest way round the cycle. After resampling, each new sample is wrapped back by the whole cycles the unwrapping added to the old sample nearest it, so the values stay in the input's own range. A curve without samples stays empty and takes the new rate.

## Errors

"Sample Rate must be a number above 0", "Start and End must be numbers", "Cycle Length must be a number above 0", "End is before Start on the curve ...", "The interval of the curve ... is too long" and "The curve ... would have too many samples".

## Curve controls

**Interpolation**, **Extend Left**, **Extend Right**, **Use Default Value** and **Default Value** are on the Curve page. Interpolation, Extend Left and Extend Right default to From Input, which keeps each input curve's own; any other choice replaces it on the changed curves. Interpolation there is how the curves are read between their samples afterwards, not how Resample makes them: that is Resample Method. **Use Default Value** gives the changed curves **Default Value** as their default value instead of the input's. Curves outside Scope pass through as they are.

## Export

**Export** and **Export Prefix** are on the Curve page. With **Export** on, the curves this node outputs drive parameters of the node **Export Prefix** names: each curve drives the dimension it is named for, the way a Fetch Knob path names it, so a curve named translate_x drives translate.x. **Export Prefix** is a node path found as the node part of a Fetch Knob path is: beside this node first, then in each group around it, or in the project only when it starts with app. Renaming that node or a group around it updates the path, unless **Export Prefix** is linked or has an expression; while it names no node it is left as written. Pasting or duplicating this node together with that node makes the copy name the pasted node; a clone keeps naming the original. A curve whose name matches no parameter of that node is listed in a warning on this node. A driven parameter cannot be edited while it is driven; turn **Export** off and its own value comes back. Neither knob makes the node cook again. For conflicts, cycles and deleting, see the Export node.

**Export Mode** is on the Curve page beside **Export**. At Replace, the default, each driven parameter takes its curve's value; at Add, the curve's value is added to the parameter's own value, so its own keys and edits show through.
