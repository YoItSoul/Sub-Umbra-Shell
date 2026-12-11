<div align="center">

<img src="assets/umbra-512.png" width="104" alt="Umbra logo">

# Sub Umbra Shell

**A fast, quiet taskbar, launcher and Alt+Tab for Windows 11.**<br>
Native C++ drawn straight on the GPU: no web views, no background CPU, and nothing to slow your PC down.

[![Release](https://img.shields.io/github/v/release/YoItSoul/Sub-Umbra-Shell?style=flat-square&color=7c6cf0&label=release)](https://github.com/YoItSoul/Sub-Umbra-Shell/releases/latest)
[![Downloads](https://img.shields.io/github/downloads/YoItSoul/Sub-Umbra-Shell/total?style=flat-square&color=2b2b36)](https://github.com/YoItSoul/Sub-Umbra-Shell/releases)
[![Build](https://img.shields.io/github/actions/workflow/status/YoItSoul/Sub-Umbra-Shell/build.yml?branch=main&style=flat-square&color=2b2b36&label=build)](https://github.com/YoItSoul/Sub-Umbra-Shell/actions/workflows/build.yml)
[![License](https://img.shields.io/badge/license-GPL--3.0-2b2b36?style=flat-square)](LICENSE)
[![Windows](https://img.shields.io/badge/Windows-11-2b2b36?style=flat-square)](https://github.com/YoItSoul/Sub-Umbra-Shell/releases/latest)
[![C++](https://img.shields.io/badge/C%2B%2B-native-2b2b36?style=flat-square)](src)
[![Ko-fi](https://img.shields.io/badge/Ko--fi-support-7c6cf0?style=flat-square&logo=kofi&logoColor=white)](https://ko-fi.com/studioblack)

<a href="https://github.com/YoItSoul/Sub-Umbra-Shell/releases/latest"><img src="https://img.shields.io/badge/Download_Sub--Umbra--Shell.zip-7c6cf0?style=for-the-badge" alt="Download Sub-Umbra-Shell.zip" height="34"></a>&nbsp;
<a href="https://github.com/YoItSoul/Sub-Umbra-Browser"><img src="https://img.shields.io/badge/Sub_Umbra_Browser-2b2b36?style=for-the-badge" alt="Sub Umbra Browser" height="34"></a>

<img src="assets/screenshots/bar.png" alt="The Umbra bar" width="900">

</div>

## What it replaces

- **The taskbar.** A dark glass bar, docked or floating, that can slide away until you need it. Pinned
  apps and open windows grouped per app, live previews on hover, and drag to reorder. Windows get the
  whole screen above it, as they should.
- **The notification area.** Your tray icons in a tidy panel of their own, with names, keyboard use and
  right-click menus. Icons come back after Explorer restarts.
- **Start search.** Press the Win key and type: apps and files show as you type. The optional file
  search reads your drives' own file tables, so every file is found in about a millisecond per key,
  with no indexing slowdown.
- **Alt+Tab.** A quick Alt+Tab jumps straight back to your last window. Hold Alt and a switcher shows a
  live picture of every window; Esc goes back, Delete closes one.
- **Clock and quick settings.** A calendar, and volume, Wi-Fi, Bluetooth and brightness in one panel.
  Both are off until you turn them on in settings.

## Small on purpose

- One program for the bar, launcher and switcher, written in C++ against Windows itself.
- It uses no CPU while you're not touching it, and frees what it doesn't need when idle.
- Every change is measured against the last one, and kept only if nothing gets slower.
- Signed by Studio Black, and uninstalling puts Windows' own taskbar back exactly as it was.

## Install

1. Download `Sub-Umbra-Shell.zip` from the [latest release](https://github.com/YoItSoul/Sub-Umbra-Shell/releases/latest)
   and extract it.
2. Run `install.cmd`. It installs the bar and launcher for you, starts them with Windows, then offers
   the fast file search, which asks for administrator once.

To remove it, run `uninstall.cmd`. The Umbra button on the bar opens its settings,
which live in `%LOCALAPPDATA%\Umbra Shell`.

## Build it yourself

Visual Studio 2022 or later with the C++ desktop tools, then:

```
build.bat
powershell -ExecutionPolicy Bypass -File tools\install-shell.ps1
```

## Also from Studio Black

[**Sub Umbra Browser**](https://github.com/YoItSoul/Sub-Umbra-Browser): a quiet, dark, private browser
for Windows, with ghost tabs through Tor, a built-in password vault and family controls. The shell
follows the browser's theme when both are installed.

## Support

Sub Umbra Shell is free, with no ads and no accounts. If it's useful to you, you can
[support it on Ko-fi](https://ko-fi.com/studioblack). Made by Studio Black.

*Sub umbra* is Latin for "under the shadow", from Psalm 17:8: "hide me under the shadow of thy wings".

GPL-3.0; see [`LICENSE`](LICENSE). Copyright (C) 2026 Studio Black.
