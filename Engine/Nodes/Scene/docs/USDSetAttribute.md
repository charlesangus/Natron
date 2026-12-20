# USDSetAttribute

Sets one attribute, of any name and of a value type picked from a menu, on the
prims a pattern matches, as overs in the node's own layer. It suits custom
attributes (`userProperties:shotName`) and schema attributes USDEditPrim has no
knob for, and it can tweak an attribute from its own value: add to it, multiply
it, or block it. With Primvar on, it edits `primvars:<name>` instead.

With no Scene input, a blank Prim Pattern or a blank Attribute Name the scene
passes through unchanged.

## Controls

- **Prim Pattern** (`primPattern`) selects the prims, as in the other scene
  nodes: a USD path expression, or a collection's members. A pattern that
  matches nothing passes the input through unchanged and sets a warning on the
  node.
- **Attribute Name** (`attributeName`) is the attribute's name, namespaces
  separated by colons. With Primvar on, it is the name after `primvars:`; a
  leading `primvars:` is accepted and dropped. A name that is not a valid
  namespaced identifier makes the node fail.
- **Value Type** (`valueType`, default `float`) is the attribute's USD value
  type: bool, int, uint, half, float, double, float2 to float4, double2 to
  double4, color3f, color4f, color3d, color4d, point3f, point3d, normal3f,
  normal3d, vector3f, vector3d, texCoord2f, texCoord2d, string, token and
  asset. Changing it rebuilds Value for the type; the old value is dropped. A
  schema attribute must be set with the type its schema gives it.
- **Primvar** (`primvar`, default off) edits `primvars:<name>` instead of the
  plain attribute.
- **Value** (`value`) is the value to set, add or multiply by, a knob of the
  Value Type. An animated value is authored as time samples. It is hidden in
  Remove mode, which authors no value.
- **Mode** (`mode`, default Replace) is what the node does with the attribute
  on each matched prim; see below.
- **Ignore Missing** (`ignoreMissing`, default off) skips the matched prims
  that lack the attribute, in every mode.

## Modes

- **Replace** sets the attribute to Value, creating it on a prim that lacks it.
  With Ignore Missing on, a prim that lacks the attribute is skipped instead,
  so only the prims that have it are set. Replace is the only mode for
  creating an attribute.
- **Add** adds Value to each matched prim's own value of the attribute,
  component by component. A negative Value subtracts.
- **Multiply** multiplies each matched prim's own value by Value, component by
  component.
- **Remove** blocks the attribute, so it reads as unauthored: its schema's
  fallback, or no value for a custom attribute.

### Add and Multiply

Each prim is combined with its own composed value of the attribute: the value
it has in the input scene, or its schema's fallback when nothing is authored.
The prims can therefore end with different results from one Value.

They take the numeric types only: int, uint, half, float, double, and the
2, 3 and 4 component vectors and colours of float and double (float2 to
float4, double2 to double4, the color, point, normal, vector and texCoord
types). Bool, string, token and asset attributes take only Replace and Remove.
The attribute's type on the prim must be the Value Type, or the node fails and
names the prim, the attribute and the two types.

- int results that leave the 32-bit range are clamped to it.
- On a uint, Value takes negative numbers in Add and Multiply, so Add can
  subtract. Results below 0 are clamped to 0 (and above the uint range to its
  top), and the node warns, naming the prims. Replace never authors a negative
  uint: Value's minimum is 0 there.
- Where the prim's value or Value is animated, the node authors a time sample
  per frame of the layer's range, each combined from the prim's value at that
  frame. A uniform attribute is authored as a single value. Otherwise the
  result is one value.
- The attribute keeps its type, custom flag and variability as the input has
  them.

A prim that lacks the attribute, or has no value of it, fails the node with a
message naming the prim and the attribute, unless Ignore Missing is on. When the
prim is under an unloaded payload, the message says so.

### Remove

Remove authors a block on each matched prim. An edit layer cannot delete the
opinion of a weaker layer, and a block is what USD offers instead: the
attribute then reads as unauthored whatever layers below the node author.
Value Type and Value play no part, and Value is hidden. A prim that lacks the
attribute fails the node, naming the prim and the attribute, unless Ignore
Missing is on.

### Ignore Missing

A prim lacks the attribute when it has neither an authored attribute of that
name nor one its schema defines. With Ignore Missing on, such prims are skipped
in every mode and the rest are edited. With it off, Add, Multiply and Remove
fail, naming each such prim, and Replace creates the
attribute on them. Skipping every prim leaves the scene unchanged.

## Primvars

With Primvar on, the attribute is `primvars:<name>`.

- Replace authors a constant-interpolation primvar. A new primvar is a scalar of
  the Value Type. A primvar the prim already has, or its schema defines, keeps
  its form: an array one (color3f[] for displayColor) is set to a one-element
  array, a scalar one to a scalar.
- Add and Multiply apply Value to every element of the existing array, keeping
  its length and its interpolation. A scalar primvar is combined as a scalar.
  The Value Type is the element type: for a color3f[] primvar, color3f.
- Remove blocks `primvars:<name>` and leaves its indices alone.

## Value Type from the stage

When Prim Pattern, Attribute Name, Primvar or the input scene is edited, and a
viewer is showing, the node looks the attribute up on the matched prims of the
input scene, in the background and without loading any payload the viewer has
not. If it finds the attribute, and its type is one the menu offers (for a
primvar, its element type), Value Type is set to it and Value rebuilt. The
lookup uses the first matched prim that has the attribute. A type the menu does
not offer, such as an array attribute that is not a primvar, leaves Value Type
as it is. Choosing a Value Type yourself cancels a lookup still running.
Opening a project keeps the saved type.

The button beside Attribute Name opens a list of the attributes the matched
prims know, each with its type: those authored on them, primvars included, and
those their schema and applied API schemas define. With Primvar on, it lists
the primvars only, by their names after `primvars:`. It is gathered the same
way as the lookup, so a viewer must be showing the node's scene, and a payload
the viewer has not loaded stays unloaded and adds nothing. Type in the filter
field to narrow it; picking a name fills Attribute Name, and the lookup then
sets Value Type. Any other name can still be typed for a new attribute.

If the type differs from what the prims have:

- In Replace, a schema attribute (one the prim's schema defines) must be set
  with the schema's type, or the node fails and says which type the schema
  gives it. For other attributes, the node warns that it is authoring the
  Value Type over the attribute's existing type, and warns if the matched
  prims have different types from each other.
- In Add and Multiply, the node fails, naming the prim, the attribute and both
  types.

## Why there is no list or append mode

Value has no array types: the menu lists scalars, vectors and colours, strings,
tokens and asset paths, not their arrays. The node therefore cannot author a
list, and cannot extend one. The only array it writes is the one-element array
of a primvar that is an array on the prim, and Add and Multiply, which apply to
every element of an existing array.
