# M1199 - GeoPrototypes Per-Row Group Pickers

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Follow-up from the PR #912 review of M1114 - Point Prune Cluster And Transform (finding 5). Each GeoPrototypes row has points/prototypes group strings but no group picker, because NodeSpec::geoGroupKnob names one knob and RepeatedBlockSpec (NativeKnobRepeat) cannot attach a picker. Extend the repeat-block spec so each row's group fields get the standard picker.

Blocked on: F48 - Scatter Toolkit batch 1 (PR #912) merging into feature/f48-scatter-toolkit, since this changes code that lands there.
