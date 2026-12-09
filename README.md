# tinybrowser

[![release](https://img.shields.io/github/v/release/AlainRichell/tinybrowser?color=4a90c2&label=release)](https://github.com/AlainRichell/tinybrowser/releases/latest)
[![downloads](https://img.shields.io/github/downloads/AlainRichell/tinybrowser/total?color=4a90c2)](https://github.com/AlainRichell/tinybrowser/releases)
[![licence](https://img.shields.io/github/license/AlainRichell/tinybrowser?color=4a90c2)](LICENSE)
[![Windows 10/11](https://img.shields.io/badge/platform-Windows%2010%2F11-4a90c2)](#requirements)
[![Architecture diagram](https://gitdiagram.com/diagram-badge.svg)](https://gitdiagram.com/alainrichell/tinybrowser?utm_source=readme&utm_medium=badge)

<img src="docs/bar.png" width="330" align="right" alt="tinybrowser's start bar: the address field, six buttons and the container name">

**A 160×90 always-on-top browser window for Windows.** Not a tab, not a side panel: a real, frameless
window that sits in a corner of your desktop over whatever else you are doing. Type an address (or a
search) and it navigates right there, with the same engine Edge uses.

**812,544 bytes.** One `.exe`. No installer, no Python, no .NET, no VC++ redistributable: copy it to
any Windows PC and it runs.

**[Download](https://github.com/AlainRichell/tinybrowser/releases/latest)** ·
**[Website](https://alainrichell.github.io/tinybrowser/)** ·
[Español](README.es.md) · [Changelog](CHANGELOG.md) · [What's left](SUGGESTIONS.md)

![tinybrowser: the window slides to the middle, the eyedropper takes the page's dark blue away and leaves the cat on the desktop, the window is saved as a snapshot and reopened from the desktop, and the cat multiplies across the screen](docs/demo.gif)

*The full sequence, 46 seconds: [docs/demo.mp4](docs/demo.mp4).*

## Why

Because a whole browser is too much for "keep an eye on this one page". A 160×90 window is small
enough to live in a corner and large enough to read once the page is scaled to fit, and it needs no
window manager gymnastics: it is always on top, it can be pinned per window, and `Ctrl+Alt+A` hides
every copy when you need the desktop back.

The other half of the idea is weight. Embedding an engine would mean tens of megabytes; WebView2 is
already part of Windows, so the program itself is a single 794 KB executable written in C++.

## How it compares

A normal browser can be pinned with PowerToys and shrunk by hand, but it still carries a whole browser
shell and one shared profile. An Electron mini-browser carries 80–150 MB of runtime to draw the same
small window. tiny is one 794 KB `.exe` on the engine Windows already ships, with per-window
containers and `.to` snapshots. The [website](https://alainrichell.github.io/tinybrowser/#compare) has
the full table; the short version is size, install and per-window identity.

## Run it

- Double click `tinybrowser.exe`. The window opens at the bottom-right corner, always on top, at the
  size of its start bar: **141×66**, the size that puts the magnifier right above the close button.
- It also takes an address: `tinybrowser.exe es.wikipedia.org` (handy for shortcuts, and for
  `--container "Work"`, see below).
- Type and press Enter. No dots means a Google search. The cursor is already in the field.
- The `.exe` is **not code-signed**, so the first run shows SmartScreen's "Windows protected your
  PC": *More info → Run anyway*. The source is here and `build.bat` builds the same binary.
- Every page is scaled so its whole width fits: at 90 px of height, without that you would see one
  corner of the page. `Ctrl` + wheel zooms by hand. The bar and the start page never scale.

## Keys

| Key | What it does |
| --- | --- |
| `Ctrl+Alt+S` | The one-line strip over the page, or back to the start bar |
| `Ctrl+Alt+Z` | Back |
| `Ctrl+Alt+D` | Duplicate this window (same size, 4 px of air, never on top of another) |
| `Ctrl+Alt+C` | Colour eyedropper: pick colours that become see-through |
| `Ctrl+Alt+F` | Toggle the mouse pass: clicks go to what is behind, or come back |
| `Ctrl+Alt++` / `Ctrl+Alt+-` | Opacity up or down, five points a press (20-100 %) |
| `Ctrl+Alt+A` | Hide every window, or bring them all back |
| `Ctrl+Alt+W` | Hide this one window; the next press brings that same one back |
| `Ctrl+Alt+G` | Save this window to a `.to` file, or load one |
| `Ctrl+Alt+L` | Mark this window for the group the next save takes (blue ring) |
| `Ctrl+Alt+0…9` | Open the snapshot that number kept, from any program; never saved means nothing |
| `Ctrl+Alt+Shift+0…9` | Keep this window as that number's snapshot, silently |
| `Ctrl+Alt+T` | A window ready to type, even with tiny closed: an unused one comes forward instead of a second |
| `Ctrl+Alt+X` | Close |

**The two side buttons of a mouse** go back and forward, with the pointer anywhere over the window or
over the strip. Nothing to go back to means nothing happens.

**Ctrl+click a link** opens it in a temporary peek: a real tiny window, same size and container, that
closes 150 ms after it loses the focus, or on `Esc`; it is born without a taskbar entry. Hold
**Shift** as well to keep it: `Ctrl+Shift+click` opens another tiny window beside this one, at the
same size, 4 px of air, same corners and no colours keyed. If the desktop has no free spot, nothing
opens, just like duplicating. Plain clicks, `target="_blank"` included, still change the current
window.

Resize by dragging any edge or corner; the minimum is **60×60**. When a page loads the window goes
to the page size, **160×90**, and comes back to the bar size when you show the bar — unless you
resized it by hand. Move it by dragging any empty spot of the bar, or `Alt` + drag anywhere, page
included.

## Containers

A container is a separate set of cookies, sessions, storage, cache, permissions and history for the
same window — the thing you need to keep two Google accounts open at once, or work and personal apart.
It is a WebView2 profile inside the same data folder, so it costs no extra browser process.

- The **Contenedor** row at the top of the options panel lists the containers that already exist;
  **Nuevo…** asks for a name in the same line and creates it. Choosing another one reloads the page in
  that profile: window, size and zoom stay.
- The brand line at the bottom-right of the bar shows the container with a coloured dot; the Default
  profile is named too, with the neutral grey dot.
- `.to` snapshots remember their container, `Ctrl+Alt+D` duplicates inside the same one, and a
  shortcut can open straight into it: `tinybrowser.exe --container "Work"`.
- The names live in `containers.ini` inside `%LOCALAPPDATA%\tinybrowser`, beside the data: updating or
  uninstalling tiny does not take the list with it, and every copy of the app reads the same one. Each
  container's data is its own folder in that same place.

## Colour transparency

`Ctrl+Alt+C` arms an eyedropper: the pointer becomes a pipette and a click anywhere on the screen
picks that colour. Everything painted in that colour disappears from **that** window (and no other),
so the desktop shows through. Pick several colours and they all go at once, up to 12; picking one
again brings it back. `Escape` or the right button leaves the eyedropper with the colours as they are.

The filter is one SVG pass over the page, computed per pixel, so it reaches animated GIFs, video and
canvas too. The **Rango del color** slider (0–40, default 5) is the tolerance: screens return a colour
that can differ by a level or two from what the page painted.

Dragging a file onto the page keeps working while colours are keyed: the window receives the drop and
hands it to the engine.

## Ghost: opacity and click-through

The options sheet over a page has **Opacidad** (20-100 %) and **Dejar pasar el mouse**. Opacity dims
the whole window on the compositor root; the colours the eyedropper already made transparent stay
transparent (the page filter and the fade multiply), so a keyed window keeps its holes and the rest
fades. Click-through sends the mouse to whatever is behind, for tracing over a video or watching a
dashboard without covering it; the strip stays usable, because it is a window of its own.
`Ctrl+Alt+F` is the switch: it turns the pass on and off, and `Alt+click` on the window also brings
the mouse back; the opacity stays as it was. `Ctrl+Alt++` and `Ctrl+Alt+-` walk the opacity five
points at a time. While the eyedropper is armed the window is shown at 100 % so it reads the page's
colour, and the fade returns when it stops. Both travel in the `.to` as `Alpha` and `Pass`, and
`Ctrl+Alt+D` and Ctrl+click copy them; a peek is born normal.

## Rounded corners

The **Esquinas** slider at the top of the options panel rounds the four corners of **that** window:
0 leaves the rectangle it has always been, and the number is the corner size in pixels (up to 256,
clipped to half the shorter side). The curve is a superellipse, not a quarter circle, so the corner
melts into the straight edge with no seam — the squircle look. The window changes shape while the
slider moves, with no reload, and resizing it leaves the corner at the size you chose. The edge is
antialiased: the page clips itself with the same curve in its own pixels, instead of the window being
cut by a system region. It is a property of the window, like the pin: each one keeps its own, `.to`
snapshots remember it and `Ctrl+Alt+D` copies it (`--radius N` from a shortcut). The start bar caps
its own radius at 10 px so its address field and buttons stay inside the shape.

## Snapshots: `.to` files

`Ctrl+Alt+G` on a page opens a save dialog and writes a **`.to`** file: the address, the window's
position and size, the zoom, the colours that were made transparent, and the opacity and mouse pass
of a ghost window. Double-clicking it in Explorer opens tiny with that window exactly as it was. It
is a text file, so you can edit the address with Notepad.

The file starts with a `[tiny]` header that names it, then the slots: `[slot0]`, `[slot1]`, … — one
window each, with its own address, rectangle, zoom, colours and container. A window saved alone is one
`[slot0]`. `Ctrl+Alt+L` marks a window with a blue ring; `Ctrl+Alt+G` on a marked window writes every
marked window, one slot each, in the order they were linked, and opening that file opens one window
per slot. `Ctrl+Alt+G` on an unmarked window still saves just that one. The group exists only while
the windows are open; nothing about it is written until you save. Files that only carried the old
`[tiny]` section, with no slots, are no longer read.

`Ctrl+Alt+Shift+0…9` keeps a window in `%LOCALAPPDATA%\tinybrowser\shortcuts\` as `0.to` … `9.to`
without a dialog, and `Ctrl+Alt+0…9` opens it again from any program; a number that was never saved
does nothing. The files are ordinary snapshots, so they can also be opened from Explorer.

**Guardar al inicio** in the options sheet keeps the current window (or its linked group) as
`startup\<site>.to`; every `.to` in `%LOCALAPPDATA%\tinybrowser\startup\` opens when you log in.
**Abrir carpeta** shows that list, and taking a file out of it is how you remove one. Only the login
entry carries `--startup`, so an update that restarts the listener does not reopen the windows.

## Options

The button with three lines and knobs opens the panel (click outside it or `Escape` closes it). The
switches are app-wide and live in `tinybrowser.ini`, next to the exe:

- **No solapar ventanas** (off by default): a window never ends up on top of another; dragging into a neighbour stops
  4 px short, diagonally it slides past.
- **Al tirar, empujar otras**: instead of stopping, the window being dragged pushes its neighbours
  aside, in right angles, by the side each one has room on. Needs the switch above, so it stays
  disabled in place while that one is off.
- **Solo en notificaciones**: no taskbar button; one tray icon for the whole app (left click shows or
  hides every window, right click has new window and exit).
- **La tira queda abierta**: the strip stays after using one of its buttons.
- **La X de la tira cierra la ventana** (off by default): the X on the floating strip closes the
  whole window; off, it closes only the strip, like the chord itself. The start window's X always
  closes that window: it is the bar, with no page behind it.
- **Rango del color**: the tolerance of the transparency, 0–40.

## Install it

The arrow-to-tray button (where reload used to be) opens the install panel. Everything happens in
your user account: no administrator rights.

- **Install** copies the exe to `%LOCALAPPDATA%\Unresolute\tinybrowser\tiny.exe`, adds that folder to
  the user `PATH`, and reassociates `.to` files with the installed copy. It also leaves a **Tiny
  Browser** entry in Settings → Installed apps, with its version and an uninstaller.
- **Update** is the same button when the installed copy is older; the versions are compared by reading
  each exe's version resource, not by file dates. **Remove** takes the PATH, the association, the icon
  and the folder away; the WebView2 data folder stays, because that is where your logins are.
- `tiny.exe --uninstall` does the same as the Settings uninstaller.

## Build

```
build.bat
```

Needs **Visual Studio Build Tools 2022 with the C++ workload** (`cl.exe`, `rc.exe`, the Windows SDK).
The build is self-contained: if the WebView2 SDK is missing, `tools/fetch-sdk.ps1` downloads it from
NuGet into `sdk/` (out of the repo) and then compiles the code and the icon resource. Out comes a
single statically linked `.exe` (`/MT`, `/O2`, `/OPT:REF`, `/OPT:ICF`).

Everything else, down to the measured details of the fit and the icon pipeline, is in the
[Spanish README](README.es.md).

## Requirements

- Windows 10 or 11, 64 bits.
- The **WebView2** runtime (the one Edge installs). It ships with Windows 11 and with most Windows 10
  machines. If it is missing, the app offers to install it: it looks for
  `MicrosoftEdgeWebview2Setup.exe` next to the exe and runs it silently, or opens Microsoft's page.

## Licence

MIT — see [`LICENSE`](LICENSE).

If tiny earns a spot on your desktop, a **star on GitHub** helps other people find it:
[github.com/AlainRichell/tinybrowser](https://github.com/AlainRichell/tinybrowser).
