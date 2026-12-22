# CurveNetTrim

Tolerance: none recorded.

Trim shortens or lengthens curves to an interval, or cuts an interval out of them and joins what is left.

The **in** input takes a set of curves. The curves that match Scope are trimmed, keeping their sample rate; the others pass through.

## Controls

**Scope** picks the curves to trim by name: names separated by spaces, where `*` matches any run of characters and `?` any one character. The default `*` matches every curve.

**Unit Values** is how Start and End are measured: Absolute takes them as times from frame 0, and Relative To Start End (the default) measures Start from each curve's first sample and End from its last, so that 0 and 0 keep the whole curve.

**Start** is the start of the interval, in Units. The default is 0.

**End** is the end of the interval, in Units. The default is 0.

**Discard** is what is removed. Exterior (the default) removes everything outside the interval; where the interval reaches past a curve's ends the curve is lengthened, the new samples coming from the curve's extend modes. Interior removes the interval itself and joins the parts before and after it.

**Units** is the unit of Start and End: Seconds (the default), Frames or Samples, a sample being one step of each curve at its own sample rate. Changing it converts nothing.

None of the controls can be animated.

## How the value is worked out

Start and End are turned into frames with each curve's own sample rate and frame rate, then rounded to the nearest sample of the curve, i and j. Exterior keeps samples i to j, so the curve starts at sample i, and samples outside the curve are read through its extend modes. Interior removes the samples from i to j that the curve has; the curve then starts at its first sample kept. A curve without samples stays empty.

## Errors

"Start and End must be numbers", "End is before Start on the curve ..." and "The interval of the curve ... is too long".

## Curve controls

**Interpolation**, **Extend Left**, **Extend Right**, **Use Default Value** and **Default Value** are on the Curve page. Interpolation, Extend Left and Extend Right default to From Input, which keeps each input curve's own; any other choice replaces it on the changed curves. **Use Default Value** gives the changed curves **Default Value** as their default value instead of the input's. Curves outside Scope pass through as they are.
