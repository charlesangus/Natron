# First Comp

This page builds a four-node comp: read an image, grade it, merge it over a background, and write the result to disk. It then renders the comp from the interface and from the command line.

The screenshots use a ColorWheel node in place of the Read node, so that they need no image file. Every other node and value is the same.

## 1. Read an image

1. In the node graph, press Tab, type `Read` and press Enter. A file dialog opens.
2. Choose an image, or a file of an image sequence. Natron creates **Read1** reading it. Cancelling the dialog creates no node.
3. With Read1 selected, press 1 to connect it to the viewer.

To read a different file later, double-click Read1 to open its panel and use the folder button next to **Filename**.

![Step 1: the source in the viewer, with its panel open](../img/getting-started/first-comp-1.png)

The viewer shows the image inside the dotted project frame. The information bar under it gives the image's format and region of definition.

## 2. Grade it

1. Press Tab, type `Grade` and press Enter to create **Grade1**.
2. Drag Grade1's **Source** input arrow onto Read1.
3. Select Grade1 and press 1 to view it.
4. In Grade1's panel, click the **4** button next to **Multiply** to split it into channels, and set **r** to `1.25` and **b** to `0.75`. This warms the image.
5. Split **Gamma** the same way and set **r**, **g** and **b** to `1.1`.

![Step 2: Grade1 after the source, with Multiply and Gamma set per channel](../img/getting-started/first-comp-2.png)

The node in the graph is labelled `(rgba.rgb)`: Grade processes the red, green and blue channels and leaves alpha alone.

## 3. Merge it over a background

1. Press Tab, type `CheckerBoard` and press Enter to create **CheckerBoard1**, the background.
2. Press Tab, type `Merge` and press Enter to create **Merge1**.
3. Drag Merge1's **B** input onto CheckerBoard1, and its **A** input onto Grade1. B is the background and A the foreground.
4. Select Merge1 and press 1 to view it.

![Step 3: Merge1 puts the graded image (A) over the CheckerBoard (B)](../img/getting-started/first-comp-3.png)

The **Operation** in Merge1's panel is `over`: A is laid over B, which shows through where A's alpha is below 1. The node shows its operation under its name. Once A is connected, Merge1 offers an **A2** input for a further foreground; this comp leaves it empty.

## 4. Write the result

1. Press Tab, type `Write` and press Enter to create **Write1**.
2. Drag Write1's **Source** input onto Merge1.
3. In Write1's panel, set **Filename** to the output path, for example `/tmp/renders/first_comp.####.exr`. The `####` is replaced by the frame number, padded to four digits, and the extension picks the file format.

![Step 4: Write1 after the Merge, with its file name set](../img/getting-started/first-comp-4.png)

**Frame Range** defaults to `Project frame range`, frames 1 to 250 in a new project.

!!! note
    A relative **Filename**, such as `renders/first_comp.####.exr` in the screenshot, is resolved against the folder of the saved project. Create that folder before rendering.

## 5. Save the project

Choose **File > Save Project As** (Ctrl+Shift+S) and save the comp as `first_comp.ntpz`. Natron projects use the `.ntpz` extension.

## Render from the interface

Use one of:

- the **Render** button at the bottom of Write1's panel;
- **Render > Render All Writers** (F5);
- **Render > Render Selected Writers** (F7), with Write1 selected.

The frames are written to the path in **Filename**.

## Render from the command line

`NatronRenderer` renders a saved project without the interface. From the folder holding `first_comp.ntpz`:

```sh
NatronRenderer -w Write1 1-10 first_comp.ntpz
```

`-w Write1` names the Write node to render and `1-10` the frames. Without `-w`, every Write node in the project renders. The command prints a progress line per frame and ends with `Write1 ==> Rendering finished`.

To write somewhere else without editing the project, give an absolute file name after the Write node's name:

```sh
NatronRenderer -w Write1 /tmp/out/first_comp.####.exr 1-10 first_comp.ntpz
```

`NatronRenderer` exits with a non-zero status if the render fails. See [Install](install.md#command-line-help) for the other options and where to find `NatronRenderer` in each artifact.
