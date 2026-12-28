<picture>
  <source media="(prefers-color-scheme: dark)" srcset="assets/branding/wordmark/svg/regular-dark.svg">
  <img src="assets/branding/wordmark/svg/regular-light.svg" alt="chrono." height="72">
</picture>

# Chrono · UMA Applications

[Español](README.es.md)

An image viewer and video player for Windows, written in native C++. Each photo or video floats over the desktop, which stays visible behind a dark scrim, and a library gathers recents, favorites, albums and folders. It is a tribute to the photo viewer of Picasa 3. The interface comes in English and Spanish, and it works with no accounts and no connection.

It is a single executable: there is nothing else to install.

## What it does

- A viewer that floats over the desktop, with zoom toward the cursor, panning with inertia, rotation, slideshow, full screen and a focus mode on black. Its toolbar of glass bubbles hides by itself.
- JPG, JPEG, JFIF, PNG, WebP, GIF, BMP, TIFF, AVIF and SVG photos. Giant ones (over 134 megapixels) are shown in pieces, as you look at them.
- Comparing two photos with a curtain you drag: one photo on each side of it, at the same zoom.
- An editor inside the viewer: crop and straighten, light and color with an automatic setting, and nine effects that combine. "Save" first copies the original into the hidden folder "Originales de Chrono", and "Restore original" brings it back.
- MP4, M4V, MKV, WebM, MOV, AVI, WMV, FLV, TS, M2TS, MTS, MPG, MPEG, 3GP and OGV videos, played with libmpv: audio tracks, subtitles (in the video or in a file beside it), chapters, a preview on the seek bar, speed, a mini player, saving or copying a frame, and going on from where a long video was left. It answers to Windows' media keys.
- A library with Recent, Favorites, albums and folders, in a sidebar you reorder by dragging, fold to icons or hide. Photos are shown whole, in a mosaic of rows, or cropped into cards of one size.
- In the library you can mark several photos at once and drag them to another program or a folder, as from File Explorer.
- Right click on a photo: copy the image or its path, save as, resize, print, open with another program, show in folder, and set as wallpaper choosing which part of the photo is used.
- Everything works from the keyboard too. The list of shortcuts is behind the keyboard button in the library's header.
- Light or dark theme (or Windows'), sounds of its own for day and night, and its own mouse pointers.

## Install

The installer is in the [latest release](https://github.com/fleshsounds/chrono/releases/latest): `Chrono_2.1.0_x64-setup.exe`. It is not signed, so Windows may show a warning before it opens.

It installs for the current user and asks for no administrator rights. It registers the supported formats and "Open with Chrono"; which program opens each file type is still chosen in Windows Settings.

Chrono opens in English. For Spanish, go to Settings › General › Language / Idioma; it changes at once.

Chrono keeps its library in `%APPDATA%\UMA Applications\Chrono 2` and its thumbnails in `%LOCALAPPDATA%\UMA Applications\Chrono 2\cache` (1 GiB at most).

## Build

You need 64-bit Windows 10 or 11 with the Visual Studio 2022 Build Tools (the C++ compiler and the Windows SDK), CMake 3.25 or later, and Ninja.

The video engine is not in this repository. Before building, put an LGPL build of libmpv for 64-bit Windows in `vendor\libmpv-2.dll`, for example the one in the `mpv-dev-lgpl-x86_64-*.7z` file of [zhongfly/mpv-winbuild](https://github.com/zhongfly/mpv-winbuild/releases). Chrono was tested with the one from October 15, 2026 (mpv `e9aac03ab`), which that repository no longer publishes.

```powershell
.\build.cmd   # leaves build\Chrono.exe with libmpv-2.dll beside it
```

`build.cmd` looks for the Build Tools in their default folder.

```powershell
.\build\Chrono.exe                         # opens the library
.\build\Chrono.exe "C:\Photos\memory.jpg"  # opens the viewer
```

The installer is built with NSIS from WSL: `MAKENSIS=/path/to/makensis.exe tools/bundle.sh` compiles and leaves `release/Chrono_2.1.0_x64-setup.exe`.

## How it is made

- `src/viewer*.cpp` is the viewer, `src/library*.cpp` the library, `src/player.*` the videos, `src/edit*` and `src/viewer_edit.*` the editor, `src/sounds.*` the sounds and `src/store.cpp` the data. Every text is in `src/words.inc`, in both languages.
- Each window is drawn with Direct2D and DirectWrite and shown with DirectComposition, so the desktop is seen behind it. Photos are decoded with WIC on threads of their own; the window never waits for one.
- The editor draws with Direct3D 11 (`src/edit.hlsl`), the same on screen as when it saves.
- The logo's pictures and the sounds are inside the executable. `tools/gen-assets.py`, `tools/gen-cursors.py` and `tools/gen-icons.py` make the files in `res/` and the `.inc` files in `src/` from `assets/`; they only need to run again when a picture, a sound, a pointer or an icon changes.

## Third-party components

- [mpv](https://mpv.io) (libmpv, with FFmpeg's libraries), under the LGPL. The installer includes it unmodified; the details are in `installer/AVISO-DE-TERCEROS.txt`.
- [Opus](https://opus-codec.org) 1.5.2, of which the CELT decoder is used (`third_party/opus`), under the BSD license.
- [Lucide](https://lucide.dev) icons, under the ISC license.
