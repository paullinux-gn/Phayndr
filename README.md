# Phayndr

Phayndr is a two-pane file manager for GNOME. Browse two folders side by side, keep a separate set of tabs in each pane, and switch to a single pane whenever you need more room. Phayndr builds on Vinder and [GNOME Files (Nautilus)](https://apps.gnome.org/Nautilus/).

## Two-pane browsing

- Press **F3** or use the toggle to the left of the breadcrumbs to toggle the second pane. Press **F6** to focus the other pane.
- Open a location in the other pane from the sidebar or folder path menu. Each pane has its own folder, history, and tab strip.
- Reorder tabs within a pane or choose **Move Tab to Other Pane** from a tab’s context menu.
- Drag the divider between the two file panes to resize them. Phayndr remembers their proportions across launches.

## Views and navigation

- Switch among an icon grid, a list, an expandable list, Miller columns and Gallery. Each folder remembers its view mode. Use **View Options** to adjust sorting, zoom, columns, captions, and hidden files.
- Press **Space** for [Quick Look](docs/quick-look.md). Browse files with the left and right arrow keys and switch between Fit Page and Fit Width for paginated documents.
- In **Columns**, right-click an item or empty space in any folder. Zoom out with **Ctrl+−** for compact 12-pixel icons. Phayndr remembers the column zoom for each folder and applies the alternating row setting.
- **Per-folder zoom** restores the last icon size when you return to a folder, including after a restart. Grid view has its own saved size, while list and expandable list share one. Folders without a saved size use the default. Press **Ctrl+0** to save the standard size for the current folder and view.
- Navigate with the segmented folder path or press **Ctrl+L** to enter a location. Path segments also accept file drops, and long paths scroll horizontally.
- Use **Search Current Folder** or **Search Everywhere** from the content pane’s headerbar. The two buttons sit next to each other.
- The sidebar groups **Places**, **Shortcuts**, and **Network**. It provides access to Home, Recent, Starred, Trash, mounted volumes, and network locations. **Computer** opens the filesystem root and uses the host root when it is available to the Flatpak.
- **Storage**, directly below the sidebar headerbar, shows how much of the home volume is used. Its horizontal bar and percentage refresh while the sidebar is visible.
- Phayndr seeds its private shortcuts from GTK bookmarks on first use. Edits to those shortcuts are independent of GNOME Files.

## Appearance

Open **Interface** from the main menu to choose **Follow System**, **Light**, **Dark**, or **Dark and Light**, which pairs a dark sidebar with a light file area. The file area has 10 px rounded corners and sits inside a background that meets the sidebar without a divider.

Adjust icon and thumbnail shadows with **Pop the Icons**, enable alternating list row colours, or choose a blur preset (**Off**, **Subtle**, **Glass**, or **Frosted**). Opacity, blur strength, menu blur, and scroll animation can be adjusted separately. Desktop backdrop blur depends on compositor support. The Flatpak integrates with the desktop’s font settings.

## File management and thumbnails

Phayndr includes local and network browsing, search, drag-and-drop, batch renaming, Trash and restore, archive compression and extraction, file properties, and permission editing. It can launch associated applications and open your default terminal in a folder. Device, network, and cloud-drive access depends on the services available on the desktop.

While Phayndr is idle, it prepares cached thumbnails for files directly inside the configured folders. If no folders are configured, it uses Pictures. Background preparation pauses during user interaction or power saver mode and respects the thumbnail preferences.

In **Preferences → General → Terminal**, enable **Open Terminal Here** and choose **System Default** or one of the supported terminals found on your host. This setting controls the folder menu, path menu, and keyboard shortcut. System Default follows [xdg-terminal-exec](https://github.com/Vladimir-csp/xdg-terminal-exec) when configured, then checks the GNOME terminal setting or the distribution’s `x-terminal-emulator` alternative. Native and Flatpak builds both resolve the terminal on the host.

## Build and run from source

Install Meson, Ninja, a C toolchain, Blueprint Compiler, and the development dependencies listed in [meson.build](meson.build), including GTK 4, libadwaita, WebKitGTK 6, libarchive, libxml2 and Poppler GLib. The native Office renderer also needs Git, Rust and Cargo.

```sh
meson setup build -Dprofile=Phayndr -Dopendoc=true --prefix="$PWD/local"
meson compile -C build
meson install -C build
XDG_DATA_DIRS="$PWD/local/share:${XDG_DATA_DIRS:-/usr/local/share:/usr/share}" \
  "$PWD/local/bin/phayndr" --new-window
```

The desktop and Flatpak application ID is `io.github.paullinux_gn.Phayndr`.

## Install or build a Flatpak

Download the x86-64 Flatpak and its checksum from the [Phayndr 1.11 release](https://github.com/paullinux-gn/Phayndr/releases/tag/phayndr-v1.11).

Build the native worker as above on x86-64, install Flatpak Builder and configure Flathub. From the repository root, stage the committed sources with the worker and its licence files.

```sh
stage=$(mktemp -d)
mkdir -p "$stage/source/preview-worker"
git archive HEAD | tar -x -C "$stage/source"
cp build/src/phayndr-office build/src/OpenDoc-LICENSE build/src/OpenDoc-NOTICE "$stage/source/preview-worker/"
flatpak-builder --user --disable-rofiles-fuse --force-clean \
  --install-deps-from=flathub --repo=flatpak-repo build-flatpak \
  "$stage/source/build-aux/flatpak/io.github.paullinux_gn.Phayndr.json"
flatpak build-bundle flatpak-repo Phayndr-1.11-x86_64.flatpak \
  io.github.paullinux_gn.Phayndr stable
flatpak install --user ./Phayndr-1.11-x86_64.flatpak
flatpak run io.github.paullinux_gn.Phayndr
```

The [Vinder Split 1.0 release](https://github.com/paullinux-gn/Phayndr/releases/tag/split-v1.0) is the original release of the split-pane app. Its Flatpak keeps its original application ID and sandbox. Phayndr installs alongside it under its own ID.

## Screenshots

| Dark and Light split view | Interface settings in Dark mode | Light split view |
| --- | --- | --- |
| ![Dark sidebar, light file panes, and the View Options menu](docs/screenshots/phayndr-dark-and-light.png) | ![Appearance and blur settings in the Interface dialog](docs/screenshots/phayndr-interface.png) | ![Light sidebar, split file panes, and the main menu](docs/screenshots/phayndr-light.png) |

## Support and licensing

Phayndr is maintained by [Paul Beyens](https://github.com/paullinux-gn), with upstream code from [Vinder](https://github.com/paullinux-gn/vinder) and the [GNOME Nautilus contributors](https://gitlab.gnome.org/GNOME/nautilus). See [LICENSE](LICENSE) and report issues on [GitHub](https://github.com/paullinux-gn/Phayndr/issues).

For upstream maintenance, [review-nautilus-upstream.sh](build-aux/review-nautilus-upstream.sh) lists Nautilus changes in a dedicated Git ref for review and selective backporting.
