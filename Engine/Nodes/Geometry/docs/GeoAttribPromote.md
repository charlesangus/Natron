# GeoAttribPromote

Tolerance: none recorded.

GeoAttribPromote moves attributes of its Source input from one element class to another, combining the values of the elements that meet at each destination element with one method. Points, vertices, primitives and the detail are the classes.

## Which elements meet

- Points to primitives: the points of the primitive. Primitives to points: the primitives that use the point.
- Vertices to points: the vertices of the point. Points to vertices: the vertex's point.
- Vertices to primitives: the primitive's vertices. Primitives to vertices: the vertex's primitive.
- Anything to the detail: every element of the original class. The detail to anything: its one value.
- Every source element is counted once per destination, in element order, even where a primitive uses a point more than once.

With **Use Piece Attribute** on, the new class's elements that share a value of the attribute **Piece Attribute** names form a piece. The piece takes the reduction over the union of the elements its members gather from, each counted once, and every member of the piece gets the same result. The piece attribute is read from the new class and may be a string, an integer or a float; it is ignored when the new class is the detail. With a piece attribute the new class may equal the original class.

A new class equal to the original class without a piece attribute is a warning, and the geometry passes through unchanged. A destination element that gathers nothing keeps the attribute's default.

## Controls

- **Original Name** lists the attributes to promote as space-separated names or globs (`*` matches any run of characters, `?` one character); a term starting with `^` removes what it matches. Nothing matching is a warning.
- **Original Class** is the class the attributes are on; **New Class** is the class they go to.
- **Use Piece Attribute** and **Piece Attribute** turn on per-piece promotion and name the piece attribute.
- **Promotion Method** combines the gathered values, per component.
- **Use Index Attribute** writes the element that supplied the result as an integer attribute on the new class: its element number in the original class, or -1 when nothing was gathered. It is offered for Maximum, Minimum, Mode, Median, First Match and Last Match. For Maximum, Minimum, Mode and Median each component picks its own value and the first component names the winner; ties go to the earliest element, and Median names the lower middle element. With more than one attribute promoted, each index attribute is **Index Attribute**, `_` and the attribute's new name.
- **Change New Name** and **New Name** rename the promoted attributes. Each `*` or `?` in the new name stands for what the matching wildcard of Original Name matched, in order: promoting `instance*` as `my*instance` renames `instanceA` to `myAinstance`. Two attributes that end up with one name are an error.
- **Delete Original** removes the original attributes, except P. Promoting a vertex attribute to a point attribute of the same name always removes the original, because a vertex and a point attribute cannot share a name.

## Methods

Numbers are combined per component.

- **Maximum**, **Minimum**, **Median** and **Mode** pick a value; a float Median of an even count is the mean of the middle two, and ties in Mode go to the value met first. NaN sorts above every number.
- **Average** and **Root Mean Square** produce floats. **Sum** and **Sum of Squares** keep the storage; integer sums wrap on overflow.
- **First Match** and **Last Match** take the first or last gathered element's whole value.
- **Array of All** collects every value into an array attribute; **Unique Values** does the same with repeated values, whole tuples compared, left out.

Strings support only Mode, First Match, Last Match, Array of All and Unique Values; any other method is an error. Array attributes cannot be promoted.

Dictionaries support Mode, First Match, Last Match, Array of All and Unique Values as they are. Every other method merges the keys of the gathered dictionaries, the later element winning a key.

The reduction itself, including the weighted methods Weighted Average, Weighted Sum, Minimum Weight, Maximum Weight, Concatenate and Concatenate in Weight Order, is shared with other nodes; this node offers the twelve that need no weights.
