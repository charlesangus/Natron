# Install

Natron is released for Linux as two artifacts. Both hold the same applications, plugins, OpenColorIO config and Python runtime; they differ only in packaging.

| Artifact | File | Use it for |
| --- | --- | --- |
| AppImage | `Natron-<version>-x86_64.AppImage` | Workstations. One self-contained file. It carries a desktop entry, icon and AppStream metadata for desktop-integration tools, but running it adds no menu entry. |
| Tarball | `Natron-<version>-linux-x86_64.tar.xz` | Render farms and shared network storage. Extract it and run the binaries in place; there is no installer. |

## System requirements

- **Linux on x86-64.** No other platform or architecture is supported.
- **glibc 2.34 or later.** The release is built on Rocky Linux 9 (EL9), which sets this floor. In practice this means Ubuntu 22.04 or later, Debian 12 or later, Fedora 36 or later, and RHEL, Rocky or Alma Linux 9 or later. Ubuntu 20.04 and older distributions are not supported.
- **A GPU with Vulkan and OpenGL drivers.** The viewer and the GPU-accelerated nodes use them. Without a usable GPU, rendering falls back to the CPU and is slower.

## Verify the download

Each artifact has a `.sha256` file beside it. Put it in the same folder as the artifact and check it:

```sh
sha256sum -c Natron-<version>-x86_64.AppImage.sha256
sha256sum -c Natron-<version>-linux-x86_64.tar.xz.sha256
```

Each prints `OK` after the file name when the download is intact.

## Run the AppImage

Make the file executable and run it. This starts the Natron interface:

```sh
chmod +x Natron-<version>-x86_64.AppImage
./Natron-<version>-x86_64.AppImage
```

The AppImage needs FUSE 2 to mount itself. If FUSE 2 is not installed, the AppImage stops with an error such as `No suitable fusermount binary found`. Run it with `--appimage-extract-and-run` instead:

```sh
./Natron-<version>-x86_64.AppImage --appimage-extract-and-run
```

Arguments after the file name are passed to `Natron`, so `./Natron-<version>-x86_64.AppImage --help` prints the command-line help.

The AppImage only starts `Natron`. To use `NatronRenderer` from an AppImage, extract it once and run the binary from the extracted tree:

```sh
./Natron-<version>-x86_64.AppImage --appimage-extract
./squashfs-root/bin/NatronRenderer --help
```

`--appimage-extract` writes the contents to `squashfs-root/` in the current folder.

## Run from the tarball

Extract the tarball and run the binaries in its `bin/` folder:

```sh
tar -xJf Natron-<version>-linux-x86_64.tar.xz
./Natron-<version>-linux-x86_64/bin/Natron
./Natron-<version>-linux-x86_64/bin/NatronRenderer --help
```

The tree can be moved or shared over the network as it is; it does not depend on its location.

## The applications

| Binary | What it does |
| --- | --- |
| `Natron` | The interface. Given a project file, it opens it. With `-b`, it renders without the interface. |
| `NatronRenderer` | Renders projects and runs Python scripts without the interface. |

On a render farm, use `NatronRenderer` rather than `Natron -b`. `NatronRenderer` exits with a non-zero status when a render fails, which schedulers rely on to detect failed jobs.

`NatronRenderer` also runs on a machine with no display. OpenGL needs a display, so without one OpenGL rendering is disabled. GPU compute uses Vulkan, which needs no display: on a machine with a hardware Vulkan GPU, the GPU nodes still render on it. Without one, everything renders on the CPU.

## Command-line help

Both binaries print the same usage with `--help` (`-h`); `Natron` adds a version banner first. `--version` (`-v`) prints the version and the commit it was built from. The general options, abridged:

```text
  -h [ --help ]
    Produce help message.
  -v [ --version ]
    Print information about Natron version.
  -b [ --background ]
    Enable background rendering mode. No graphical interface is shown.
    When using NatronRenderer or the -t option, this argument is implicit
    and does not have to be given.
    If using Natron and this option is not specified, the project is loaded
    as if opened from the file menu.
  -t [ --interpreter ] <python script file path>
    Enable Python interpreter mode.
  --clear-cache
    Clears the image cache on startup.
  --clear-openfx-cache
    Clears the OpenFX plugins cache on startup.
  --list-models
    Lists the AI models Natron can download, with their task, whether they
    are installed and their licences, then exits.
  --download-model <id>
    Downloads and installs the AI model with the given id, then exits.
  --no-settings
    When passed on the command-line, the Natron settings will not be restored
    from the preferences file on disk so that Natron uses the default ones.
  --setting name=value
    Sets the named Natron setting to the given value.
  -c [ --cmd ] "PythonCommand"
    Execute custom Python code passed as a script prior to executing the Python
    script or loading the project passed as parameter.
```

The help goes on to describe rendering a project (`-w` to pick a Write node, frame ranges such as `1-10` or `1-10:2`, `-i` to replace a Read node's file, `-l` to run a script after loading, `-s` for render statistics), running a Python script (`-o` to replace an Output node with a Write node), and the interpreter mode. [First Comp](first-comp.md#render-from-the-command-line) shows a project render.

## Settings and caches

Natron follows the XDG base directories. With the default `XDG_CONFIG_HOME` and `XDG_CACHE_HOME`, it uses:

| Path | Contents |
| --- | --- |
| `~/.config/INRIA/Natron.conf` | Preferences, keyboard shortcuts and window layout. Preferences are edited in **Edit > Preferences** (Shift+S). |
| `~/.cache/INRIA/Natron/` | The on-disk caches, among them the OpenFX plugin cache (`OFXLoadCache`) and the viewer cache (`ViewerCache`). |
| `~/.cache/Natron/tier/` | The disk tier: rendered images that no longer fit in RAM, shared between Natron sessions pointing at the same folder. |
| `~/.Natron/` | Your own Python scripts and PyPlugs, such as `init.py`. Natron creates the folder on first start. |

To move the caches:

- **Disk cache path** in the Caching tab of the Preferences, or the `NATRON_DISK_CACHE_PATH` environment variable, sets the cache folder. The change takes effect after a restart.
- **Disk Tier Location**, in the same tab, sets the disk tier folder. It also takes effect after a restart.

## Environment

Both artifacts carry their own OpenColorIO config, OpenFX plugins, fontconfig configuration and Python runtime. Do not set `OCIO`, `OFX_PLUGIN_PATH`, `PYTHONHOME` or `PYTHONPATH` before running Natron: they can point it at configs or plugins that do not match the bundled versions.
