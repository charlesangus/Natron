# M488 - Curve Operators And Curve VOP

The operator set for F32 - Curve Networks, plus a kernel path for curves. M486 - Curve Network Core shipped the network (`CurveNetwork`), the cook scheduler, the sample set and four generators (`curve_Constant`, `curve_Wave`, `curve_Noise`, `curve_Fetch`), all `CurveNetNode`s in `Engine/Nodes/Network/CurveNet/`. This milestone adds the operators: Math, Lag, Filter, Spring, Limit, Shift, Trim, Stretch, Resample, Cycle, Slope, Area, Merge, Rename, Delete, Switch, Blend, Layer Mix (the weighted layer composition M453 - Follow Animation Layer uses) and Expression. Each one ports every control of its reference operator, with defaults. It also gives the kernel language (M482 - Geometry VOP Node, `Engine/Kernel/`, `Engine/Nodes/Network/Kernel/`) a curve context. `CurveKernelContext` and `CurveKernelBinding` run a program once per curve over all its samples, with `@V`, `@I`, `@C`, `@Frame` and `@Time`. Two nodes use it: Curve Wrangle (`curve_Wrangle`, text) and Curve Kernel Graph (`curve_KernelGraph`, a kernel network nested inside a Curve Network).

## Scope

**Out:**
- Sources beyond the generators: M489 - Curve Sources From Shapes, Tracks And Cameras, M490 - Curve Sources From Images And Audio.

**Assumptions:**
- Unconfirmed: the full list is checked against the Houdini CHOP docs in `.local/docs/houdini/nodes/chop/` when this is elaborated, and the docs never name Houdini.

## Decisions

- 2026-12-23 — Curve Kernel Graphs get their own Output node with a V port in this milestone, not as a follow-up (user). Node icons in network tiles must not overlap the title or ports (user spotted it in the screenshots).
- 2026-12-22 — Curve Kernel Graph ends in a Write Attribute named V; the shared Output node has no V port (implementer). The graph's own user knobs aren't read as parameters; it is creatable only inside a curve network.
- 2026-12-22 — Merge keeps its spec's Align and Rate Match (PM): combining curves onto one frame is the point of Merge; the user's own-range rule is for single-input operators. Rename's knobs are `renameFrom`/`renameTo` (`from` is a Python keyword); combining nodes sit in the Combine category; Layer Mix has a Layer Count (0-7, default 1) (implementer).
- 2026-12-22 — Stretch/Resample defaults (implementer): Resample Method Linear, Resample's Method New Rate Same Time Range, Cycle Length 360 behind the Correct For Cycles toggle; Constant Area scales values by new rate over old so the area over time is kept.
- 2026-12-22 — Stretch and Resample name their own method knob `resampleMethod` (Resample Method), since the Curve page already has `interpolation`; Resample's Cycle Length is a value range used to unwrap wrapping values, not a time (PM).
- 2026-12-22 — Cycle: neighbouring cycles share their boundary sample; blending treats the cycles as endless, so the output loops; Add ramps the jump into the earlier cycle; Bias bends u to u + Bias·u·(1−u); Step offsets cycle c by c × (last − first) and is off with Mirror Cycles (implementer).
- 2026-12-22 — Implementation departures (implementer): Spring's script name is `initialConditionsFromCurve` to match its label; Slope has the shared Units knob (default Seconds); Area's Unit Values defaults to Relative To Start End; Lag Magnitude uses the Up values only; input ports `in1` and up are curve ports without a knob so Show Port can reveal and hide them.
- 2026-12-22 — Operators keep each input curve's own range and sample rate (user); their Curve page hides range and rate, and interpolation and extend default to From Input.
- 2026-12-22 — Multi-input nodes have a fixed 8 input ports, 2 or 3 shown, the rest revealed through Show Port (user).
- 2026-12-22 — The Curve Expression node uses the kernel language, compiled once through the Curve Wrangle path (user).
- 2026-12-22 — M488 runs before M487 - Curve Export And curveNet() (PM): both touch `CurveNetNode` and `CurveNetCookScheduler`, and M487 is waiting on M590 - Non-Modal Notifications's files. M487 merges F32 in after M488 lands.
- 2026-12-14 — (user) Kernel graph containers are `<Context>KernelGraph`: `ParticleKernelGraph` (not PopVOP), `ImageKernelGraph`, `CurveKernelGraph`. Inner nodes use plain names (Read Attribute, Write Attribute, Read From Input, Context, Code, Select, Group, If, For Loop, While Loop). Decided in M482 - Geometry VOP Node.
- 2026-12-21 — (user) Channel Network is renamed Curve Network: Natron's channels are image channels. A network curve is a "curve" everywhere: `CurveWrangle`, `CurveKernelGraph`, plugin ids `curve_*`.
- 2026-12-22 — (planner) The reference list was checked during elaboration. These controls are left out on purpose: Time Slice, Unload, Graph Color and Graph Color Step (they have no meaning in a network that cooks its whole range into a cache); every "Use Current Frame", "Relative to Current Frame" and "Current Time Slice" choice (a cook may not read the timeline's frame, `CurveNetNode.h` cook contract); Export Prefix (M487 - Curve Export And curveNet() adds it to every node's Curve page).
- 2026-12-22 — (planner) Time-valued knobs (filter width, lag, shift amounts and so on) take a shared `units` choice: Seconds (the default, matching `curve_Wave`'s period), Frames or Samples. Changing it converts nothing.
- 2026-12-22 — (planner) Lag and Spring are discretised exactly for an input that is constant across each sample step. Lag uses the first-order response with time constant lag / ln 10, so the output covers 90% of a step in `lag`. Spring uses the matrix exponential of the mass-spring-damper system per step. A step input therefore matches the closed form to 1e-12 at every sample.
- 2026-12-22 — (planner) Layer Mix composes each layer as `(1 - w) * below + w * layer` (Override) or `below + w * layer` (Add). Override is exact at w = 0 and w = 1, which the acceptance test needs.
- 2026-12-22 — (planner) Curve kernels run on the CPU only. A cook is at most a few million samples, so a GPU dispatch would cost more than it saves.
- 2026-12-22 — (planner) Pending the user's answers to the elaboration questions, the tasks assume three things. Operators keep each input curve's own range and rate. Multi-input nodes have a fixed set of input attributes, revealed through the existing Show Port menu. Expression uses the kernel language, not Python.

- 2026-12-23 — (user) UAT round 1: (1) adding/removing/opening nodes makes the Curve Editor's view jump, so it's hard to follow; curve networks need a better way to set what the Curve Editor views. (2) Generators like Wave shouldn't have a frame range, they should generate infinitely; Wave -> Shift otherwise basically doesn't work. Both to be fixed in this milestone.
- 2026-12-23 — (user) Unbounded generators: generators default to an Unbounded range and cook only the frames consumers demand (pull-based demand pass, demand in the cook key). Where an unbounded curve needs a start (Shift Absolute/End Position, Lag, Spring, Area), it starts at the project range start.
- 2026-12-23 — (user) The Curve Editor's visible range adds to the demand, rounded to blocks, so panning shows real values past the project range.
- 2026-12-23 — (user) Curve Editor view: try both approaches for comparison in UAT. (A) a Viewed flag on one curve node per network (default Output); (B) a Curve Viewer node inside curve networks with numbered inputs, number keys switch the shown input like the image viewer. When a network has a Curve Viewer node it drives the editor; otherwise the Viewed flag does. Either way panels opening/closing and node add/delete no longer change what is shown or the zoom; reframe only on F/A or when the viewed node/input changes; curve colours are stable per name.
- 2026-12-23 — (user) Wide Curve Editor views: past the project range, a wide view cooks unbounded curves at about one sample per pixel instead of every frame, so cost stays bounded at any zoom; where individual frames are visible, values are per frame and exact.
- 2026-12-23 — (PM, from the user's viewer semantics) A curve network's viewed curves (Curve Viewer's shown input, else the Viewed node) draw in the Curve Editor with no row selected, like the image viewer shows its input; selection still picks, highlights and decides F framing. Ordinary knob curves keep select-to-show. Unbounded curves frame on the project range for F/A.
- 2026-12-24 — UAT round 2 (user, build 96c075bc38): keep the **Curve Viewer node**, drop the Viewed flag (approach A). Viewer polish, in this milestone: (1) creating it with a node selected whose output is connected must not insert it in-line (it has no output); (2) every Curve Network always has exactly one Curve Viewer, created with the network; (3) viewer lock like the image Viewer's; (4) it must be able to view the Output node (default connection) — user suggests it attach to a whole node rather than a port, avoiding a special case; (5) viewer pipes hidden unless the viewer is selected; (6) viewing a node shows every curve in a distinct readable colour (some drew black on the dark background).

## Phase 488.1: Operator Foundation

- [x] M488.P1.T1 — Shared operator attributes and a per-curve cook helper
  - files: new `Engine/Nodes/Network/CurveNet/CurveNetOperator.{h,cpp}`, new `Tests/Network/CurveNetOperator_Test.cpp`
  - approach: A namespace beside `CurveNetGenerator` (`CurveNetGenerator.h`). Attribute builders: `scopeAttribute()` (`scope`, Scope, a curve-name pattern through `matchCurveNames()` in `CurveNetNamePattern.h`, default `*`); `unitsAttribute()` (`units`, Units: Seconds, Frames, Samples, default Seconds) with `toSamples(value, units, curve)` and `toFrames(...)` helpers that use the curve's own rate and fps; `inputAttributes(count, shown)` (port-only `in`, `in1` … `in<count-1>`; the first `shown` sit in `defaultPorts`, and the rest are revealed through the node graph's Show Port menu, `Gui/NodeGraph35.cpp:614`); `rateMatchAttribute()` (`rateMatch`, Rate Match: First Input, Maximum, Minimum, Error, default First Input). `cookScopedCurves(context, input, scope, fn, out, error)` runs `fn(const SampledCurve& in, CurveNetDescription* outDesc)` for every scoped curve of `input`, in parallel over curves like `CurveNetGenerator::cookCurves`, polling cancel every `kCurveNetCookCancelInterval` samples. `outDesc` starts as a copy of the input curve's description (name, start, rate, fps, interpolation, extends, default, samples). Unscoped curves are copied through bit for bit, in input order. The result does not depend on the thread count.
  - verify: `CurveNetOperator.ScopeLeavesOthersBitIdentical`, `.ThreadCountIndependent`, `.UnitsConvertSecondsFramesSamples` (rate 48 at fps 24), `.CancelStopsWithinInterval`, `.EmptyInputGivesEmptySet`. Bundled gtest: no GTEST_SKIP, no ASSERT_TRUE(ptr).
  - size: L

- [x] M488.P1.T2 — An operator form of the Curve page
  - files: `Engine/Nodes/Network/CurveNet/CurveNetNode.{h,cpp}` (`addCurvePage`, `resolveCookSettings`, `refreshCurvePageEnabled`), `Tests/Network/CurveNetNode_Test.cpp`
  - approach: `addCurvePage(layout, CurvePageKind::Operator)` keeps Interpolation, Extend Left, Extend Right and Default Value, each with a leading "From Input" choice, which is the default (Default Value gets a `useDefaultValue` toggle). It hides Curve Range, Start, End and the sample-rate knobs. `CurveNetCookContext` then carries `fromInput` flags, and `CurveNetOperator::cookScopedCurves` applies only the overrides the user set. `CurvePageKind::Generator` (the default argument) keeps today's page bit for bit. This must stay compatible with M487.P2.T5, which adds Export and Export Prefix to the same page: rebase onto it if it has landed.
  - verify: `CurveNetNode.OperatorPageHidesRange`, `.FromInputKeepsInputInterpolationAndExtend`, `.OverrideExtendApplies`; all existing `CurveNetNode*` and `CurveNetDocs*` pass unchanged.
  - size: M

- [x] M488.P1.T3 — Aligning and rate-matching several inputs
  - files: new `Engine/Nodes/Network/CurveNet/CurveNetAlign.{h,cpp}`, new `Tests/Network/CurveNetAlign_Test.cpp`
  - approach: `alignAttribute()` (`align`, Align: Extend To Min Max, Stretch To Min Max, Shift To Minimum, Shift To Maximum, Shift To First Interval, Trim To First Interval, Stretch To First Interval, Trim To Smallest Interval, Stretch To Smallest Interval; default Extend To Min Max). `alignInputs(inputs, align, rateMatch, *aligned, *error)` returns one common (start, rate, sampleCount) frame and, for each input curve, a sampler that reads it on that frame. Stretch maps the input interval linearly onto the target interval. Shift moves the start. Trim cuts, and extends through the curve's own extend modes. Rate Match picks the common rate: Error refuses rates that differ, naming both. This is pure; no node yet.
  - verify: `CurveNetAlign.<OneTestPerAlignChoice>` against hand-computed sample arrays, `.RateMatchMaximumResamples`, `.RateMatchErrorNamesRates`.
  - size: L

## Phase 488.2: Value Operators

Every node task in this phase and the next two does the same set of things. It creates `Engine/Nodes/Network/CurveNet/CurveNet<Op>.{h,cpp}` with `PLUGINID_CURVE_<OP>` "curve_<Op>". It adds a `register…Plugin()` call in `Engine/AppManager.cpp` (~2358-2363). It writes `Engine/Nodes/Network/CurveNet/docs/CurveNet<Op>.md`, adds it to `Engine/CMakeLists.txt` (~230 list, ~296-300 alias `curve_<Op>.md`) and adds an `expectKnobsDocumented` line to `Tests/Network/CurveNetDocs_Test.cpp` (~119). Its tests go in a new `Tests/Network/CurveNet<Op>_Test.cpp` (globbed). Labels are the readable script names, every reference control is ported with a default, the operator's Curve page form comes from P1.T2, and `scope` comes from P1.T1. Docs and search aliases never name other applications.

- [x] M488.P2.T1 — `curve_Limit`
  - files: per the phase note, `CurveNetLimit`
  - approach: Category "Filters". `type` (Type: Off, Clamp, Loop, Zigzag; default Off), `maximum` (1), `minimum` (-1), `positiveOnly` (off), `normalize` (off), `quantizeValue` (Quantize Value: Off, Ceiling, Floor, Round; default Off), `valueStep` (1), `valueOffset` (0), `quantizeIndex` (Quantize Index: Off, Ceiling, Floor, Round; default Off), `indexStep` (1, in `units`), `indexOffset` (0). The order follows the reference: quantize the index, then the value, then limit.
  - verify: `CurveNetLimit.ClampLoopZigzag`, `.PositiveOnly`, `.Normalize`, `.QuantizeValueAndIndex`, `.OffIsBitIdentical`.
  - size: M

- [x] M488.P2.T2 — `curve_Slope` and `curve_Area`
  - files: per the phase note, `CurveNetSlope`, `CurveNetArea`
  - approach: Category "Filters". Slope: `type` (Type: Slope, Acceleration, Acceleration Of Slope), `method` (Method: Previous And Current, Current And Next, Previous And Next; default Previous And Next), in value per second. Area: `order` (Order: First, Second, Third), `firstConstant`, `secondConstant`, `thirdConstant` (0), `unitValues` (Unit Values: Absolute, Relative To Start End), `start`, `end` (in `units`), with trapezoidal integration over [start, end] and the constants added after each pass.
  - verify: `CurveNetSlope.RampGivesConstant`, `.ParabolaAcceleration`, `.MethodsDifferAtEnds`; `CurveNetArea.ConstantIntegratesToRamp`, `.SecondOrderWithConstants`, `.RangeLimits`; `CurveNetArea.SlopeOfAreaRoundTrip` (1e-9).
  - size: M

- [x] M488.P2.T3 — `curve_Filter`
  - files: per the phase note, `CurveNetFilter`
  - approach: Category "Filters". `type` (Type: Gaussian, Left Half Gaussian, Box, Left Half Box, Edge Detect, Sharpen, Despike; default Gaussian), `effect` (Effect, 0-1, default 1), `filterWidth` (Filter Width, default 0.1 in `units`), `spikeTolerance` (Spike Tolerance, default 0.1, enabled for Despike only), `passes` (Passes, default 1, int ≥ 1). The kernel weights are normalised. Beyond the curve's ends, samples are read through the curve's extend modes, so a cycled curve filters seamlessly. Edge Detect is input minus Gaussian, and Sharpen is input plus Edge Detect.
  - verify: `CurveNetFilter.BoxOfConstantIsConstant`, `.GaussianMatchesReferenceWeights`, `.LeftHalfIsCausal`, `.DespikeRemovesSingleSpike`, `.EffectZeroIsIdentity`, `.PassesCompose`.
  - size: L

- [x] M488.P2.T4 — `curve_Lag`
  - files: per the phase note, `CurveNetLag`
  - approach: Category "Filters". `method` (Method: Lag Value, Lag Amplitude, Lag Magnitude), `lag` (Lag, 2D Up Down, default 0.1 0.1 in `units`), `overshoot` (Overshoot, 2D, default 0 0), `clampSlope` (off), `maxSlope` (2D, 1 1), `clampAcceleration` (off), `maxAcceleration` (2D, 1 1). Discretised as in Decisions. Lag Magnitude treats all scoped curves as one vector and uses only the first component of each pair, which means the scoped curves must share range and rate; anything else is an error naming the curves. Up and down are per the method's definition.
  - verify: `CurveNetLag.StepMatchesClosedForm` (a step input, rate 24 and 48; every sample within 1e-12 of `x1 + (x0 - x1) * exp(-t ln10 / lag)`), `.UpDownAsymmetric`, `.ClampSlopeLimitsVelocity`, `.ClampAccelerationLimits`, `.MagnitudeMixedRangesError`, `.ZeroLagIsIdentity`.
  - size: L

- [x] M488.P2.T5 — `curve_Spring`
  - files: per the phase note, `CurveNetSpring`
  - approach: Category "Filters". `springConstant` (Spring Constant, 100), `mass` (Mass, 1, > 0), `dampingConstant` (Damping Constant, 1), `inputEffect` (Input Effect: Position, Force; default Position), `initialFromCurve` (Initial Conditions From Curve, on), `initialPosition` (0), `initialSpeed` (0). Each step uses the exact matrix exponential for the input held over the step, as in Decisions.
  - verify: `CurveNetSpring.StepMatchesClosedFormUnderdamped`, `.CriticallyDamped`, `.Overdamped` (each within 1e-12 of the analytic solution at every sample), `.ForceInput`, `.InitialConditions`.
  - size: L

## Phase 488.3: Time Operators

- [x] M488.P3.T1 — `curve_Shift` and `curve_Trim`
  - files: per the phase note, `CurveNetShift`, `CurveNetTrim`
  - approach: Category "Time". Shift: `reference` (Reference: Start Position, End Position), `unitValues` (Absolute, Relative To Start End), `start`, `end`, `scrollOffset` (Scroll Offset), in `units`; samples are kept and only the start moves. Trim: `unitValues`, `start`, `end`, `discard` (Discard: Exterior, Interior; default Exterior). Interior joins the two outer parts. The output curve's range comes from these knobs.
  - verify: `CurveNetShift.SamplesBitIdenticalStartMoves`, `.EndReference`, `.ScrollOffset`; `CurveNetTrim.ExteriorKeepsRange`, `.InteriorJoins`, `.RelativeUnits`.
  - size: M

- [x] M488.P3.T2 — `curve_Stretch` and `curve_Resample`
  - files: per the phase note, `CurveNetStretch`, `CurveNetResample`, a shared `Engine/Nodes/Network/CurveNet/CurveNetResampling.{h,cpp}`
  - approach: Category "Time". Shared interpolation for the new samples: No Interpolation, Linear, Cubic, Pulse Preserve, Constant Area (the area-preserving box average). Stretch: `interpolation`, `unitValues`, `start`, `end`, `lengthScale` (Length Scale, 1), `reverseInterval` (Reverse Interval, off). Resample: `method` (Method: Same Rate New Interval, New Rate Same Time Range, New Rate Same Index Range, New Rate New Interval), `sampleRate` (Sample Rate, 24), `unitValues`, `start`, `end`, `interpolation`, `correctForCycles` (off), `cycleLength` (Cycle Length, in `units`).
  - verify: `CurveNetResampling.ConstantAreaPreservesSum`, `.PulsePreserveKeepsPeaks`; `CurveNetStretch.DoubleLength`, `.Reverse`; `CurveNetResample.EachMethod`, `.SameRateSameRangeBitIdentical`, `.CycleCorrection`.
  - size: L

- [x] M488.P3.T3 — `curve_Cycle`
  - files: per the phase note, `CurveNetCycle`
  - approach: Category "Time". `cyclesBefore`, `cyclesAfter` (0, fractional allowed), `mirrorCycles` (off), `blendStartToEnd` (off), `blendMethod` (Blend Method: Preserve Length, Overlap Sequences, Insert Blend Region), `shape` (Shape: Linear, Ease In, Ease Out, Ease In Ease Out, Cubic, Add), `region` (Region, in `units`, 0), `bias` (Bias, -1..1, 0), `step` (Step, off), `stepScope` (Step Scope, a curve pattern, `*`). The output range grows by the cycles. Extend modes come from the Curve page.
  - verify: `CurveNetCycle.TwoAfterRepeatsBitIdentical`, `.Mirror`, `.FractionalCycles`, `.BlendRegionContinuous` (value and slope continuous at the seam), `.StepAccumulates`.
  - size: L

## Phase 488.4: Combining And Structure

- [x] M488.P4.T1 — `curve_Rename`, `curve_Delete` and `curve_Switch`
  - files: per the phase note, `CurveNetRename`, `CurveNetDelete`, `CurveNetSwitch`
  - approach: Category "Combine". Rename: `from` (From, pattern, `*`), `to` (To, expanded names, with the `[a-b]` ranges `expandCurveNames` takes). A count mismatch or a duplicate result is an error. Delete: `delete` (Delete: Scoped Curves, Non Scoped Curves), `selectCurves` (Select Curves: By Names, By Numbers), `curveNames`, `curveNumbers`, `curveValue` (Curve Value: Off, Completely Within Range, Partially Within Range, Completely Outside Range), `valueRange` (2D), `selectConstant` (Select Constant Valued Curves). Switch: inputs from P1.T1 (8, 2 shown), `firstInputIsIndex` (First Input Is Index), `index` (Index, int, may be animated, read at frame 1 like other whole-cook values). An index out of range clamps, with a warning.
  - verify: `CurveNetRename.PatternRanges`, `.DuplicateErrors`; `CurveNetDelete.EachSelectMode`; `CurveNetSwitch.IndexPicksInputBitIdentical`, `.FirstInputIsIndex`.
  - size: M

- [x] M488.P4.T2 — `curve_Merge`
  - files: per the phase note, `CurveNetMerge`
  - approach: Category "Combine". Inputs from P1.T1 (8, 2 shown), `align` and `rateMatch` from P1.T3, `duplicates` (Duplicates: Make Unique Names, Keep First, Keep Last; default Make Unique Names, which appends a number). Curves keep input order.
  - verify: `CurveNetMerge.UniqueNames`, `.KeepFirstKeepLast`, `.AlignStretch`, `.ThreeInputsOrder`.
  - size: M

- [x] M488.P4.T3 — `curve_Math`
  - files: per the phase note, `CurveNetMath`
  - approach: Category "Combine". Inputs (8, 2 shown). `preOp` and `postOp` (Pre Op and Post Op: Off, Negate, Positive, Root, Square, Inverse), `combineCurves` (Combine Curves) and `combineInputs` (Combine Inputs) (each Off, Add, Subtract, Multiply, Divide, Average, Minimum, Maximum, Length), `matchBy` (Match By: Curve Name, Curve Number), `matchFailure` (Match Failure: Error, Warning, Ignore), `align` and `rateMatch` (P1.T3), `preAdd` (0), `multiply` (1), `postAdd` (0), `fromRange` and `toRange` (2D, 0 1 and 0 1). The order follows the reference. Division by zero gives the curve's default value and a warning, never NaN.
  - verify: `CurveNetMath.MultiplyByTwoExact` (the acceptance baseline for P5.T4), `.CombineInputsByName`, `.CombineCurvesLength`, `.RangeMapping`, `.MatchFailureModes`, `.DivideByZeroWarns`.
  - size: L

- [x] M488.P4.T4 — `curve_Blend`
  - files: per the phase note, `CurveNetBlend`
  - approach: Category "Combine". Input 0 holds the weight curves, inputs 1… the sources (8, 3 shown). `method` (Method: Proportional, Difference), `omitFirstWeight` (Omit First Weight Curve, off), `rotationBlending` (Rotation Blending: Euler, Shortest Path Linear, Shortest Path Fast Linear), `useRotationHint` (off), `rotationHint` (3D, 0). Rotation triples are curves named `<prefix>rx`/`ry`/`rz`, blended as quaternions and converted back near the previous sample (or near the hint). Proportional weights are normalised and a zero sum takes input 1.
  - verify: `CurveNetBlend.ProportionalNormalises`, `.DifferenceFromBase`, `.ShortestPathNoFlip`, `.RotationHintPicksBranch`.
  - size: L

- [x] M488.P4.T5 — `curve_LayerMix`
  - files: per the phase note, `CurveNetLayerMix`
  - approach: Category "Combine". Input 0 is the base and inputs 1… are layers (8, 2 shown). A row block like `CurveNetConstant`'s `RepeatedBlockSpec` (`CurveNetConstant.cpp:87`) holds one row per layer input: `layerName` (Layer Name), `layerWeight` (Layer Weight, 1, animatable, sampled per sample), `layerMode` (Layer Mode: Override, Add; planner addition), `layerMute`, `layerSolo`. `activeLayer` (Active Layer, int) is stored for M453 and does not change the result. Layers apply bottom to top as in Decisions. Solo zeroes the other layers.
  - verify: `CurveNetLayerMix.WeightZeroReturnsBaseExactly`, `.WeightOneReturnsLayerExactly` (bitwise; the acceptance item), `.AddMode`, `.MuteSolo`, `.AnimatedWeight`.
  - size: L

## Phase 488.5: Curve Kernels

- [x] M488.P5.T1 — Let the scheduler cook any curve cookable, not only `CurveNetNode`
  - files: new `Engine/Nodes/Network/CurveNet/CurveNetCookable.h`, `Engine/Nodes/Network/CurveNet/CurveNetNode.{h,cpp}`, `Engine/Nodes/Network/CurveNet/CurveNetCookScheduler.{h,cpp}` (`Job::node` ~102, `curveNetNodeOf` ~345, `quitCooksOf` ~1056), `Gui/CurveNetEditorContext.cpp`, `Tests/Network/CurveNetCookScheduler_Test.cpp`
  - approach: This is a pure refactor. `CurveNetCookable` declares `resolveCookSettings`, `passesFirstInputThrough`, `cook`, `dependsOnProjectFrameRange` and the cook-contract doc, moved from `CurveNetNode.h`. `CurveNetNode` implements it, and the scheduler and GUI cast to it. Make `CurveNetNode::sampleKnob` a public static, so a builder can sample knobs.
  - verify: every existing `CurveNet*` test passes unchanged; `CurveNetCookScheduler.CooksNonNodeCookable` (a test-only cookable).
  - size: M

- [x] M488.P5.T2 — Record the knob behind each generated parameter
  - files: `Engine/Nodes/Network/Kernel/KernelCodegen.{h,cpp}` (`KernelGenResult`, ~839 and ~876), `Tests/Network/KernelCodegen_Test.cpp`
  - approach: `KernelGenResult` gains `std::map<std::string, KnobIWPtr> parameterKnobs`, filled wherever `nodeParameters[name]` is set from a time-varying knob. This is additive: the geometry cook ignores it. It lets a curve cook sample the knob at every sample instead of using the value at `options.time`.
  - verify: `KernelCodegen.ParameterKnobsNameAnimatedKnobs`; all `KernelCodegen*`, `KernelCodegenGroup*` and `GeoKernelGraph*` pass.
  - size: M

- [x] M488.P5.T3 — The curve kernel context, binding and run
  - files: new `Engine/Nodes/Network/CurveNet/CurveKernelBinding.{h,cpp}`, new `Engine/Nodes/Network/CurveNet/CurveKernelCook.{h,cpp}`, new `Tests/Network/CurveKernelBinding_Test.cpp`
  - approach: `CurveKernelBinding : KernelBinding` (`Engine/Kernel/KernelBinding.h`). Its builtins are `I` (sample index), `C` (curve index), `Frame`, `Time` (seconds, as `CurveNetGenerator::sampleSeconds`), plus `NumSamples` and `NumCurves` (planner). Its one attribute is `V` (float, read and write); `@opinput1_V` reads input 1's curve of the same name at the sample's frame, or the default when there is none. It also offers `ch`, `chf`, `chi`, `chv` and `chramp` over per-sample parameter tables, and `curveSample(input, curve, index)`, `curveSampleAt(input, curve, frame)` and `curveName()` (planner), checking literals at compile time through `checkLiteralArgument`. `CurveKernelContext : KernelContext` (`KernelContext.h`) has 2 inputs and standard attribute `V`. `CurveKernelCook` compiles with a cache keyed on source and parameter kinds, as `GeoKernelCook::compile` does (`GeoKernelCook.h`). It runs through `kernelRun` (`KernelRunner.h:170`) with one item per scoped curve and `beginItem` returning the sample count. Output descriptions come from the input (P1.T1). Before the run it samples every `parameterKnobs` entry with `CurveNetNode::sampleKnob`. Runs are CPU only. If M952 - Kernel Function Catalogue is on the branch by then, add every builtin and function to `Engine/Kernel/KernelCatalogue.json`.
  - verify: `CurveKernelBinding.VTimesTwo`, `.BuiltinsPerSample`, `.OpInput1ByName`, `.CurveSampleReadsNeighbours`, `.AnimatedChPerSample`, `.UnknownAttributeCompileError`, `.ThreadCountIndependent`.
  - size: L

- [x] M488.P5.T4 — `curve_Wrangle`
  - files: per the phase note, `CurveNetWrangle` (category "Kernels")
  - approach: A `CurveNetNode`. `snippet` (Snippet, multi-line kernel code; call `setAsKernelCode("curve")` if M954 - Kernel Code Editor And Highlighting is on the branch), `scope`, `createParameters` (Create Parameters button, mirroring `GeoWrangle::createParameters`, `GeoWrangle.h:137`), user parameters read by `ch`, and inputs `in` and `in1`. Compile errors are the cook error with "line L, column C". Cooks with P5.T3.
  - verify: `CurveNetWrangle.VTimesTwoEqualsMathMultiplyBitwise` (against P4.T3's Math, the acceptance item), `.CompileErrorReported`, `.CreateParametersAddsKnobs`, `.ScopeLimitsCurves`.
  - size: M

- [x] M488.P5.T5 — `curve_Expression`
  - files: per the phase note, `CurveNetExpression` (category "Kernels")
  - approach: `curvesPerExpression` (Curves Per Expression, 1), `expressionCount` (Expression Count, 1-6, default 1), `expression1` … `expression6` (default `@V`). Curve c takes expression ((c / curvesPerExpression) mod expressionCount) + 1. Each expression is wrapped as `@V = <expr>;` and compiled once through P5.T3. This follows the recorded answer to question 3; if the user picks Python, re-plan this task only.
  - verify: `CurveNetExpression.RoundRobin`, `.MatchesWrangle`, `.BadExpressionErrorNamesIndex`.
  - size: M

- [x] M488.P5.T6 — Let a curve network host a curve kernel graph
  - files: `Engine/Nodes/Network/NetworkBuilder.{h,cpp}` (`registerBuilderPlugin`, `acceptsPlugin` ~118, `refusesNewNode` ~268-304), `Tests/Network/CurveNetwork_Test.cpp`
  - approach: `registerBuilderPlugin` gains `hostTargets`, the targets of the graphs the builder may sit in, kept apart from the targets it builds for. `CurveKernelGraph` builds for `kKernelTarget` and is hosted in `kCurveNetTarget`. Every other builder keeps the rule at `NetworkBuilder.cpp:302`, so the "cannot be created inside another one" refusal stays for them.
  - verify: `CurveNetwork.AcceptsCurveKernelGraph`, `.StillRefusesNestedCurveNetwork`; `KernelGroup*` and `KernelContextNodes*` pass.
  - size: M

- [x] M488.P5.T7 — `curve_KernelGraph`
  - files: new `Engine/Nodes/Network/CurveNet/CurveKernelGraph.{h,cpp}`, `Engine/AppManager.cpp` (register beside ~2338 with P5.T6's host target), new `Engine/Nodes/Network/CurveNet/docs/CurveKernelGraph.md` plus `Engine/CMakeLists.txt` alias, new `Tests/Network/CurveKernelGraph_Test.cpp`
  - approach: It is `NetworkBuilder + NetworkPorts + KernelContextProvider + CurveNetCookable`, mirroring `GeoKernelGraph` (`GeoKernelGraph.h:92`) and `KernelGroup`'s ports (`KernelGroup.h:158`). Curve ports are `in` and `in1`, and the output is `out`. `populateNewGraph` creates Input 0, Input 1 and Output. `resolveCookSettings` and `cook` call `generateKernelCode` (`KernelCodegen.h`) with `CurveKernelContext`, then P5.T3. Messages go on inner nodes, as `GeoKernelGraph::InnerMessage` does. It has `scope`, a `viewCode` button and the operator Curve page. Edits to inner nodes move its hash (`appendExtraHashSources`).
  - verify: `CurveKernelGraph.ReadMultiplyWriteEqualsWrangle` (bitwise), `.AnimatedParameterPerSample`, `.InnerErrorOnNode`, `.EditInsideRecooks`, `.SaveLoadRoundTrip`.
  - size: L

- [x] M488.P5.T8 — View Code for any kernel graph
  - files: `Engine/Nodes/Network/Kernel/KernelContext.h` (new `KernelCodeSource` interface carrying `CodeSnapshot`), `Engine/Nodes/Geometry/GeoKernelGraph.{h,cpp}`, `Engine/Nodes/Network/CurveNet/CurveKernelGraph.{h,cpp}`, `Gui/KernelCodeDialog.cpp` (~243), `Gui/KnobGuiButton.cpp` (~259)
  - approach: Move `CodeSnapshot` and `getCodeSnapshot()` to an interface that both graphs implement. The GUI casts to the interface instead of `GeoKernelGraph`. Only the cast changes in the GUI.
  - verify: `Tests/gui/geo_kernel_graph_workflow.py` passes unchanged; the P6.T3 script checks View Code on a curve graph.
  - size: M

## Phase 488.6: Icons, Menus And GUI Checks

- [x] M488.P6.T1 — Icons for every new node
  - files: new `tools/icons/src/CurveNet<Op>.svg` and `Gui/Resources/Images/NativeNodes/CurveNet<Op>.png` for the 22 nodes (counting each node of a combined task once), each layout's `icon`
  - approach: Draw in the style of the M486 icons (`tools/icons/src/CurveNetWave.svg`), then render the PNGs with the existing icon tool.
  - verify: `Tests/gui/node_icons_present.py` passes with every `curve_*` plugin.
  - size: M

- [x] M488.P6.T2 — Toolbar categories in the curve network
  - files: `Tests/gui/curve_network_toolbar.py` (~24, ~71-75)
  - approach: The network toolbar now has Generators, Filters, Time, Combine and Kernels buttons, plus Backdrop and Dot. Update the expected button count and the per-category id lists.
  - verify: the script passes and saves `curve_network_toolbar.png`.
  - size: M

- [x] M488.P6.T3 — GUI workflow scripts and screenshots
  - files: new `Tests/gui/curve_operators_workflow.py`, new `Tests/gui/curve_kernel_graph_workflow.py`
  - approach: At 1920x1080, build Wave → Lag → Math, and two inputs → Layer Mix revealing a third port through Show Port. Read the curve view samples against engine values. Build a Curve Wrangle with `@V *= 2`, then a Curve Kernel Graph (dive in; Read Attribute V → Multiply → Write Attribute V) whose curve equals the wrangle's, and open View Code. Save one screenshot per state, one file each: the operator network, the Layer Mix panel, the wrangle panel, the kernel graph inside, and View Code. Do not call `parentItem()`. Use `.set(x, y)` for 2D knobs.
  - verify: both scripts pass under explicit `--gui`; five screenshots are produced for F32's UAT.
  - size: M

## Phase 488.7: UAT Round 1 — Unbounded Generators And A Stable Curve Editor

- [x] M488.P7.T1 — Demand pass
  - files: `Engine/Nodes/Network/CurveNet/CurveNetCookScheduler.{h,cpp}`, `CurveNetCookable.h`, `CurveNetCookContext.h`, `Tests/CurveNet*_Test.cpp`
  - approach: Before cooking, compute each node's demanded frame range top-down from the roots (Output, export, the Curve Editor's view). Add `inputDemand(outputDemand, input)` to cookables (identity by default). Key cooks on (hash, demand).
  - verify: gtest: same hash with a new demand recooks; unchanged demand reuses the cook.
  - size: L
- [x] M488.P7.T2 — Unbounded range mode
  - files: `CurveNetNode.{h,cpp}`, `CurveNetSampleSet.h`, generator nodes
  - approach: Add Unbounded to the Curve page range choice, the generators' default. Unbounded curves carry the flag and a nominal range (the project range); they cook exactly the demanded frames.
  - verify: gtest: Wave -> Shift +50 equals Wave at f-50 on every project frame to 1e-12.
  - size: M
- [x] M488.P7.T3 — Per-operator input demand
  - files: Shift, Stretch, Filter, Slope, Cycle, Resample, Lag, Spring, Area, Align/Merge and the other operators under `Engine/Nodes/Network/CurveNet/`
  - approach: Map output demand to input demand per operator (point-wise pass-through, Shift subtracts its offset, filters widen by width, Stretch scales). Absolute/End Position and history operators start an unbounded input at the project range start.
  - verify: one exactness gtest per operator family.
  - size: L
- [x] M488.P7.T4 — Editor view drives demand; unbounded display
  - files: `Gui/CurveNetCurveGui.cpp`, `Gui/CurveNetEditorContext.cpp`
  - approach: Add the editor's visible range, rounded to blocks, to the viewed node's demand; draw unbounded curves without the extend tint.
  - verify: Xvfb: pan past the project range and read real Wave values there.
  - size: M
- [x] M488.P7.T5 — Stable Curve Editor view: Viewed flag and Curve Viewer node
  - files: `Gui/CurveEditor.cpp`, `Gui/CurveWidget.cpp`, `Gui/CurveNetEditorContext.cpp`, `Engine/Nodes/Network/CurveNet/CurveNetwork.cpp`, node-graph tile flag drawing, a new `curve_Viewer` node, `Tests/gui/curve_editor_view.py` (new)
  - approach: Viewed flag (hotkey + menu, default Output) and a Curve Viewer node with numbered inputs (number keys switch, like the image viewer); the Curve Viewer node drives the editor when present. Panels of nodes inside a network add no rows; removing a row never recentres; cooks never reframe; F/A or a viewed change reframes; stable colour per curve name.
  - verify: GUI script: add, delete and open nodes and check the editor's zoom and shown curves are unchanged; switching Viewer inputs by number key changes the shown curve; screenshots of both approaches.
  - size: L

**Verification gate:** One build per phase with the full ctest; PR CI green, including debug asserts. In `Tests`: `CurveNet*:CurveKernel*:KernelCodegen*:KernelCodegenGroup*:KernelGroup*:KernelContextNodes*:GeoKernelGraph*`. In `GuiTests`: `CurveNetCurveGui*:CurveNetworkUndo*`. GUI scripts with explicit `--gui`: `Tests/gui/curve_operators_workflow.py`, `Tests/gui/curve_kernel_graph_workflow.py`, `Tests/gui/curve_network_toolbar.py`, `Tests/gui/curve_network_workflow.py`, `Tests/gui/curve_net_view.py`, `Tests/gui/geo_kernel_graph_workflow.py`, `Tests/gui/kernel_group_ports.py`, `Tests/gui/node_icons_present.py`, `Tests/gui/curve_editor_view.py`. P6.T3's screenshots, one file each, go to F32's collected UAT.
- 2026-12-22 — P1 committed fa30c1cf4e, P2 committed 1497f4051d on milestone/m488-curve-operators (compile and tests pending in gate 2).
- 2026-12-22 — P3.T1 and P3.T3 committed c25609c461.
- 2026-12-22 — P3.T2 committed 72141d0bab.
- 2026-12-22 — P4 committed 93a6022b1a.
- 2026-12-22 — P5 committed 31b202a223 (first implementer hit its turn cap; a second finished T6-T8).
- 2026-12-22 — P6 committed d36519e8ee (21 icons, toolbar categories Generators/Filters/Time/Combine/Kernels, GUI scripts curve_operators_workflow and curve_kernel_graph_workflow). Gate 4 build green for P1-P3.
- 2026-12-23 — Curve Output node (kernel_CurveOutput, V only) and title-bar tile icons in a033efb834/392fa26104. Gate 10 (run 51134904091) green: ctest 1556/0, 5 GUI scripts pass. UAT staged as build/appimages/Natron-m488-curve-operators.

## Phase 488.8: UAT Round 2 — Curve Viewer Polish (code 3959ac7e3e)

Decisions (user, 2026-12-24): whole-node viewer inputs; colours fixed per name at a readable lightness (no in-view reassignment); the viewer tile shows "Viewing: <node>" plus lock lines.

- [x] M488.P8.T1 — Remove the Viewed flag
  - files: CurveNetwork.{h,cpp} (viewedNode knob, get/setViewedNode, getEditorNode fallback), Gui/NodeGraph40.cpp, NodeGraph.h, NodeGraph35.cpp, NodeGraph25.cpp, ActionShortcuts.{h,cpp}, GuiApplicationManager10.cpp, NodeGraphUndoRedo.{h,cpp} (viewed command), NodeGui.{h,cpp} (tile eye), CurveNetEditorContext.{h,cpp}, Tests/Network/CurveNetViewed_Test.cpp → CurveNetViewer_Test.cpp, docs/CurveNetViewer.md
  - approach: delete approach A entirely; getEditorNode() = the Curve Viewer's shown input, null when none.
  - verify: gtest CurveNetViewer*; `rg -i 'viewed(Node|Flag)|CurveViewed'` empty.
  - size: M
- [x] M488.P8.T2 — Whole-node viewer inputs
  - files: NetworkNode.h (port flag), NetworkPorts.cpp, CurveNetViewer.cpp, Gui/Edge.cpp, Gui/NodeGraph15.cpp, NodeGui.cpp
  - approach: a whole-node input accepts any node of the network including ones with no outputs, keeps an empty output name; pipe starts at the node body. Demand pass ignores the viewer as a consumer.
  - verify: gtest: Output connects to input1, undo/redo, save/reload, Output cook/demand unchanged, cycle check.
  - size: L
- [x] M488.P8.T3 — Exactly one Curve Viewer per network (after T1, T2)
  - files: NetworkNode.h, NetworkBuilder.cpp, CurveNetwork.cpp, Engine/AppInstance.cpp, Gui/NodeGraph40.cpp, toolbar/Tab menu
  - approach: every network (GUI or Python/headless, new/loaded/pasted/duplicated) holds one viewer, input1 on Output; second refused; not user-deletable; removed from toolbar/Tab menu.
  - verify: gtest for each creation path and undo; delete refused.
  - size: M
- [x] M488.P8.T4 — No in-line insert for nodes without outputs
  - files: Gui/NodeGraph05.cpp, Engine/NodeGroup.cpp
  - approach: an output-less node created with a connected node selected is placed below and connected like an output node; downstream links untouched.
  - verify: GUI test.
  - size: S
- [x] M488.P8.T5 — Curve Viewer input locks (after T2)
  - files: CurveNetViewer.{h,cpp}, Gui/NodeGraph30.cpp, NodeGraph25.cpp, CurveEditor.cpp, NodeGraphUndoRedo.{h,cpp}
  - approach: Alt+N / Alt+Shift+N lock/unlock like the image Viewer (secret lockedInputN knobs, undoable, gone node cleared); N recalls a locked input in graph and Curve Editor; tile label "Viewing: <node>" plus lock lines.
  - verify: gtest lock/recall/clear/undo; GUI Alt+2 on Wave, select Noise, 2 shows Wave.
  - size: M
- [x] M488.P8.T6 — Viewer pipes hidden unless selected
  - files: CurveNetViewer.cpp
  - approach: default hideInputs true.
  - verify: GUI pipe visibility check.
  - size: S
- [x] M488.P8.T7 — Readable curve colours, fixed per name
  - files: Gui/CurveWidget.cpp (colourForName), CurveNetCurveGui.cpp, CurveNetEditorContext.cpp
  - approach: perceptual colour at fixed readable lightness, hue from a well-mixed name hash (so x/z, sx/sz differ); less dimming while cooking, none after an error.
  - verify: gtest luminance floor over all hues and x/z hue separation; GUI contrast check; screenshot.
  - size: M
- [x] M488.P8.T8 — GUI scripts and docs (last)
  - files: Tests/gui/curve_editor_rows.py, curve_editor_view.py, curve_network_toolbar.py, curve_net_view.py, docs
  - verify: Phase 488.7 gate list passes.
  - size: M
- 2026-12-24 — UAT round 3 (user): accepted, with one last fix and no further UAT: new nodes are placed left to right, following the flow, in every port-style graph (curve networks and the other port-style network graphs), not top to bottom.
- 2026-12-24 — Shipped: PR #763 squash-merged into feature/f32-channel-networks as 860714d232 (gate 28 green, PR CI 51694578577 green).
