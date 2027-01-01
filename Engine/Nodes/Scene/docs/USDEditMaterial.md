# USDEditMaterial

Edits a material that is already in the scene. Pick the material with Material
Path, press Load, then dive into the node: its network holds the material's
shaders, and you change them as in a USDMaterialBuilder. The node writes back
only what you changed, at the material's own path, so every prim the material is
assigned to keeps it. With nothing changed, or no material at Material Path, the
scene passes through as it came in.

Use it when a material comes from a file you do not own, such as a USD asset
exported from another application, and you want to change a value, rewire a
shader or add one without rebuilding the material.

## Workflow

1. Connect the scene to the node's first input.
2. Set Material Path to the material, such as `/Looks/Body`. The Scene Graph
   panel's row menu has Edit Material, which adds the node, sets the path and
   loads the material in one step.
3. Press Load. The node reads the material from the input scene, as the viewer
   has it loaded, and builds its network.
4. Shift and double-click the node to dive in. Shift and double-click a Group
   (a NodeGraph of the material) to enter it. Edit values on the shaders'
   panels, connect and disconnect ports, add shaders from the Tab menu and
   delete the ones you do not want.
5. The viewer and the scene out of the node show the edited material at once.

The node's own input 0 is the scene, carried inside by the Scene node, which
cannot be deleted. Each Input node you add inside gives the node an image input
after it, which an image shader can read as in a USDMaterialBuilder.

The node's graph, and each Group in it, holds a Viewer that shows any shader
node on a tile, sphere or shader ball, as in a USDMaterialBuilder. Load and
Reset To Scene keep the Viewer, still showing the shader it showed.

## Load and Reset To Scene

Load reads the material at Material Path from the input scene as it is now.
Loading the same material again keeps your edits and takes everything else from
the scene, so a change upstream reaches the network without losing yours. Edits
whose shader is gone from the scene cannot be kept; the node lists them.

Loading a different material over a network that holds edits is refused, as it
would throw the edits away. Reset To Scene replaces the whole network with the
material as the scene has it now and drops every edit. Both are undoable as one
step, and the knobs show what was loaded until Load is pressed again.

Neither loads payloads, so a material inside a payload that is not loaded is
refused.

## What is written back

The node compares the network with what it loaded and authors only the
differences, as overs on the material's own prims:

- **Values** of inputs that differ from the loaded ones, including animated
  values, as their time samples. A value set back to the loaded one is not an
  edit.
- **Links**: a connection moved to another shader, or broken. The whole
  connection list is written, so no weaker opinion of the source layers merges
  into it.
- **Added shaders and Groups**: authored in full under the material, or under
  the NodeGraph holding them, named apart from the prims already there.
- **Deleted shaders**: the prim is deactivated, not removed from its layer.

Everything you did not touch stays as the file has it. Shaders the node cannot
build, because their nodedef is unknown or they have no `info:id`, appear as
read-only placeholders: you can connect to their outputs, but the prim itself
is never changed.

## Warnings

- A Load that cannot keep an edit, because its shader is gone or changed in the
  scene, lists it in the load's report.
- A load refused (no material at the path, a different material over edits, a
  material in an unloaded payload) says why and changes nothing.
- Edits that could not be written back, such as one on a prim no longer in the
  scene, are skipped and reported once each.

## Check Renderer

Check Renderer picks a renderer, and the node marks, with a warning whose text
is the reason, each shader its Output cannot be translated for: MaterialX nodes
whose nodedef the renderer's backend does not support, placeholders, and nodes
read by a node that cannot take them, such as a Cycles Height To Normal read by
anything but a Normal Map. A Group holding a marked shader shows a summary of
them, and the panel shows the count. Marks follow every edit, and None clears
them. The check never changes what the node authors.

The check judges shaders by type and connections, not by their values, so it can
differ from the render: a shader behind a mix or weight of 0, which the
translation drops, is still marked, and a MoonRay Height To Normal whose height
does not come from UVs is not. A shader read only across a Group's edge is not
checked against its reader.

## Rebuilding a BSDF material as OpenPBR for MoonRay

A material built from separate BSDF nodes (a mix of dielectric and diffuse BSDFs
feeding a surface) has no MoonRay translation, and Check Renderer set to MoonRay
marks those shaders. To render it in MoonRay, rebuild it with one OpenPBR
surface:

1. Set Check Renderer to MoonRay to see what is marked.
2. Inside the node, add an OpenPBR Surface from the Tab menu.
3. Set its Base Color, Specular Roughness, Metalness and the rest from the
   marked BSDFs' values, or connect the images and shaders that fed them to the
   same inputs.
4. Connect the OpenPBR Surface to the Output node's `mtlx_surface` terminal, in
   place of the old surface. The marks clear once nothing marked is reachable.
5. Delete the BSDF shaders that are no longer used, if you want them gone. They
   are deactivated on the stage.
