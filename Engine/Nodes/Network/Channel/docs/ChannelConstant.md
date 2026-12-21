# ChannelConstant

Tolerance: none recorded.

Constant makes channels that hold a value you type, one row for each channel name pattern. Use it for values that you want to set by hand, animate with keyframes, or drive with an expression.

The optional **in** input takes a set of channels; the channels made here are added to the ones of the same name, and the others pass through.

## Rows

**Row Count** is how many rows the node has, from 0 to 1024. The default is 1. Each row sits in a group called Row 1, Row 2 and so on.

**Name** is the channel name of the row. The default is channel1, channel2 and so on. A name can be a pattern that makes several channels at once. Write several names separated by spaces; `[1-3]` counts from 1 to 3; `[xyz]` lists letters. So `t[xyz]` makes the channels tx, ty and tz. Name cannot be animated.

**Value** is the number the channel holds. The default is 0. It can be animated, linked or driven by an expression, and is read at every sample frame. All channels made by one row hold the same value.

Two rows cannot make the same channel name. The error names the channel and both rows.

## Channel controls

The controls on the Channel page are shared by Constant, Wave, Noise and Fetch Knob.

**Channel Range** chooses the frames the channels cover. Project Range uses the project's frame range. Custom uses **Start** and **End**, in frames; they are enabled only when the range is Custom. The range cannot end before it starts. When End falls between two samples, the later sample is the last one.

**Override Sample Rate** turns on **Sample Rate**, in samples per second. With it off, the rate is the project frame rate: one sample per frame. The sample rate and the frame rate must be above 0.

**Interpolation** is how values between samples are worked out: Hold keeps the earlier sample, Linear (the default) draws straight lines, and Cubic draws a smooth curve.

**Extend Left** and **Extend Right** decide what the channel does before its first sample and after its last one. Hold (the default) keeps the end value. Default Value uses **Default Value**, which is 0 unless you change it. Cycle repeats the channel. Mirror repeats it back and forth. Slope carries on in a straight line along the slope at the end.

**Default Value** is the number used outside the range when Extend is set to Default Value.

A disabled node, or a disabled group around it, passes its first input through unchanged.

Frames are converted to seconds with the project frame rate. Controls that decide the shape of the whole channel, such as the name, cannot be animated. A control that can be animated, linked or driven by an expression is read at every sample; any other is read once. An expression on a control that is read once is evaluated at frame 1.
