# CurveNetRename

Tolerance: none recorded.

Rename gives curves new names. Their samples, settings and order stay as they are.

The **in** input takes a set of curves.

## Controls

**Rename From** picks the curves to rename: names separated by spaces, where `*` matches any run of characters and `?` any one character. A name without either may count with `[1-3]` or list letters with `[xyz]`, so `t[xyz]` picks tx, ty and tz. The default `*` picks every curve.

**Rename To** gives the new names: names separated by spaces, where `[1-3]` counts and `[xyz]` lists letters. The names are given in turn to the curves Rename From picks, in the order the curves come in, whatever the order of the names in Rename From. The default is empty, which renames nothing.

Neither control can be animated.

## How the value is worked out

Rename From and Rename To are expanded to two lists. The picked curves, in input order, take the names of the second list one after the other. Every other curve keeps its name.

## Errors

"Rename From matches N curves and Rename To gives M names" when the two counts differ, "The curves "a" and "b" would both be named "c"" when two curves would end up with the same name, and the errors of a malformed name pattern.

## Curve controls

**Interpolation**, **Extend Left**, **Extend Right**, **Use Default Value** and **Default Value** are on the Curve page. Interpolation, Extend Left and Extend Right default to From Input, which keeps each input curve's own; any other choice replaces it on the renamed curves. **Use Default Value** gives the renamed curves **Default Value** as their default value instead of the input's. The other curves pass through as they are.
