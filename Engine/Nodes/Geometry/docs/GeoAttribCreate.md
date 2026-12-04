# GeoAttribCreate

Tolerance: none recorded.

GeoAttribCreate adds attributes to the geometry of its Source input, each with a default for every element and a constant value for the elements of a group. Only the attribute pages the values land in are written; everything else stays shared with the input. To give each element its own value, use GeoWrangle.

## Selecting

- **Group** selects the elements that receive the value, with element numbers and ranges, group names or globs, attribute comparisons and the `!` and `^` prefixes. A blank group selects every element.
- **Group Type** says whether the group holds points, vertices or primitives. Guess from Group reads it from the pattern: a group name means the class that has such a group, and plain numbers mean points. A group of another class than an attribute is converted to it: for points, the points of the selected vertices or primitives; for vertices, the vertices of the selected points or primitives; for primitives, those whose points or vertices are all selected. A detail attribute always takes the value.

## Attributes

**Number of Attributes** sets how many attributes the node creates. Each one has its own controls. Every attribute is made from the input, never from the attributes the entries above it made, so two entries with one name leave the result of the later one.

- **Enable** turns an attribute off without losing its settings.
- **Name** is the attribute's name. A name that is not made of letters, digits and underscores, or that starts with a digit, is an error unless **Encode Invalid Attribute Names** is on, which turns any text into a valid name. Names starting with `xn__` are encoded names; the text can be recovered from one.
- **Existing Name** decides what happens when the input already has an attribute of that name and class: use the better type, size and precision (the existing attribute is widened to the larger size, the higher precision, and float over integer, and its values outside the group are kept), report an error, report a warning and keep the existing attribute, or replace it.
- **Class** is point, vertex, primitive or detail.
- **Type** is float, integer, vector (three floats), string, a float, integer or string array, a dictionary, or a dictionary array. Arrays start empty on every element and take no values.
- **Type Qualifier** says what the components mean, which decides how transforms and exports treat the attribute: position, vector, normal, colour, quaternion, transform matrix or texture coordinate. Guess from name gives N a normal, Cd a colour, P a position, uv a texture coordinate, orient a quaternion, v and up vectors and transform a matrix, when the size fits; other names get none. Only floats that are not arrays carry one, and an explicit qualifier whose size does not fit is an error. Texture coordinates leave as USD texture coordinate primvars.
- **Precision** is 32 or 64 bits, for floats and integers.
- **Size** is the number of components, from 1 to 16.
- **Default** is the value of the elements the group does not select. It has four components, and components past the fourth are zero.
- **Write Values** writes **Value** on the selected elements. Off leaves every element at the default.
- **Value** is the value of the selected elements, with four components.
- **String** is the value of a string attribute.
- **Dictionary** is the value of a dictionary attribute, as a JSON object. Invalid text is an error that gives the character it was found at.
