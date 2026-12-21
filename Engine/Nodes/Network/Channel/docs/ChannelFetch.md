# ChannelFetch

Tolerance: none recorded.

Fetch Knob turns parameters elsewhere in the project into channels. Name a parameter, such as the position of a Transform node, and the channels follow its values over time, whether the parameter holds keyframes, a link or an expression.

It has no input. Only the output is connected.

## Knobs

**Knobs** is a list of paths separated by spaces. A path is `Node.knob` or `Node.knob.x`. A node inside a group is written with the group first: `Group.Node.knob.x`.

Without a dimension at the end, every dimension of the parameter is fetched. A dimension name at the end, such as `.x`, picks just that one.

The parameter part may hold `*` and `?`. `*` stands for any characters and `?` for exactly one character, as in `Transform1.s*`. They match the numeric parameters of the node that can be animated, in the node's own order. Wildcards are allowed in the parameter part only, not in node names.

## Finding the node

A node path is looked up in the group that holds this node first, then in each group around it up to the project. The nearest group that holds a node of that name wins, even when that node does not have the parameter; the search does not go on past it. Starting the path with `app.` looks in the project only.

## Following a rename

Renaming a node, a group around it, or the parameter changes the text in **Knobs** to match. The exception is when Knobs is itself linked to another parameter: then it is left alone. A parameter that cannot be found is looked for again after any change in the project.

## Channel names

**Channel Names** decides what the channels are called:

- Knob Name (the default): the parameter's name, such as `size` or `translate_x`.
- Node And Knob: the node's name joined to it, such as `Transform1_translate_x`.
- Custom: the names in **Custom Names**.

**Custom Names** is a name pattern, written like the names of a Constant node, that gives one name for every fetched value. It is enabled only when Channel Names is Custom. The number of names must match the number of fetched values; otherwise the error reads "Custom Names has N names for M fetched values".

## Values

Yes/no, whole-number and choice parameters are converted to numbers. A curve without an expression is sampled. An expression or a link is evaluated at every sample frame.

## Errors

- `"<path>" is not the path of a parameter, such as Node.parameter or Node.parameter.x`
- `Only the parameter in "<path>" may hold * or ?`
- `There is no parameter "<path>"`
- `"<path>" is not a number`
- `The parameter Knobs (knobs) cannot have an expression`

A parameter that fails while sampling shows `"<path>": <problem>`.

## Circular references

A fetch that would depend on itself is refused with a persistent error on the node. The error clears when you change the path. The messages are:

- "Fetching <Node.knob> forms a cycle: it depends on this node".
- "Fetching <Node.knob> forms a cycle: this network drives it". Outside a network, the ending is "this node drives it".
- "Fetching <Node.knob> forms a cycle: it depends on <X>, which this network drives".

A refused fetch makes no dependency. When several fetches form one cycle, all of them are refused. A parameter driven by a channel node depends on that node's whole network.

## Channel controls

**Channel Range** chooses the frames covered: Project Range, or Custom with **Start** and **End** in frames. **Override Sample Rate** turns on **Sample Rate**, in samples per second; off, it is one sample per frame. **Interpolation** is Hold, Linear (the default) or Cubic. **Extend Left** and **Extend Right** choose what happens outside the range: Hold (the default), Default Value, Cycle, Mirror or Slope. **Default Value** is used outside the range by Default Value; it is 0 unless you change it.
