<div align="center">

# Project Little Angels

**An unofficial native Windows port of Bayonetta 2 for the Nintendo Switch, made by static recompilation.**

English · [Português](README.pt.md)

[![Build](https://github.com/startuga/project-little-angels/actions/workflows/build.yml/badge.svg?branch=main)](https://github.com/startuga/project-little-angels/actions/workflows/build.yml)
![Windows 10 and 11](https://img.shields.io/badge/Windows-10_%7C_11-1b6fb3)
![C++20](https://img.shields.io/badge/C%2B%2B-20-1b6fb3)
![Vulkan 1.3](https://img.shields.io/badge/Vulkan-1.3-1b6fb3)
[![License: GPL-3.0](https://img.shields.io/badge/License-GPL--3.0-1b6fb3)](LICENSE)

<img src="docs/images/menu.png" width="820" alt="Main menu of the launcher: Play, Options and Quit">

</div>

> [!IMPORTANT]
> **Nothing of the game is in this repository**: no code, pictures, sounds or keys. You need your own copy of the game, dumped from
> your own cartridge and console. Please do not ask here where to get one.

## What it is

The program translates the code of the game (version 1.2.0) from the processor of the Switch to C++, instruction by instruction, and
compiles it for Windows on your own PC. The processor of the console is not emulated: what runs in the end is a normal Windows program.
Around the translated code there is a new runtime that does what the console did:

- the system functions of the console, for files, threads, sound and controllers;
- the graphics, from the ones of the console to Vulkan, with the shaders of the game translated to SPIR-V;
- a launcher that installs the game, changes its options and starts it.

By default the game looks and plays as on the console. **Every improvement is an option that can be turned off.**

## Features

| | |
|---|---|
| **Picture** | Internal resolution from 720p to 8K · 21:9 and up to 32:9 · field of view from 50° to 70° · anisotropic filtering up to 16x |
| **Frame rate** | More than 60 fps, up to unlimited, with the game itself still at its own speed · cutscenes at 60 fps instead of 30 |
| **Upscalers** | NVIDIA DLSS (with a choice of model), AMD FSR and Intel XeSS, from Native AA to Ultra Performance |
| **HDR** | HDR10 and scRGB, with separate brightness for the picture and the HUD, and detail above white in the 3D scene |
| **Shadows and light** | Shadows up to 8 times larger and 4 times farther · ambient occlusion with XeGTAO or GTVBAO · fixes for blinking and vanishing shadows |
| **Textures and HUD** | A sharper filter for textures up close · contours of the HUD drawn again for high resolutions · ASTC textures decoded by the CPU or the graphics card |
| **Controls** | Keyboard and mouse with an exact camera, PlayStation, Xbox and Switch controllers · the game shows the buttons of what you are using |
| **Sound** | From mono to 7.1, mixed by the game itself for those speakers |

The same options are in the launcher and in a menu over the game (**F5**), where you see each change at once.

**F6** opens a second menu, with cheats (Invincible, Infinite Health, Infinite Magic, Infinite Jumps, and halos worth up to 4 times more)
and with all the chapters, to go to any of their 240 starting points while you play. Cheats are always off when the game starts. Before the
first one, or before you go to another place, the save is copied to `savedata before cheats`, next to `savedata` in the folder of the game:
to go back, close the game and put the files of that copy in `savedata` again.

<div align="center">
<table>
<tr>
<td><img src="docs/images/graphics.png" width="560" alt="Graphics page of the launcher, with the options of the upscaler"></td>
<td><img src="docs/images/in-game-menu.png" width="290" alt="The same options in the menu inside the game"></td>
</tr>
<tr>
<td align="center">Options in the launcher</td>
<td align="center">Menu inside the game (F5)</td>
</tr>
</table>
<table>
<tr><td><img src="docs/images/cheat-menu.png" width="580" alt="The two pages of the second menu: the cheats, and the points of a chapter"></td></tr>
<tr><td align="center">Cheats and chapters (F6)</td></tr>
</table>
</div>

## State of the project

The game runs and is playable. An automatic player went through 240 places in all the chapters without a crash, but only for about 25
seconds in each. That is not the same as somebody playing from the beginning to the end, so please report what you find.

It was developed on a single PC, with an NVIDIA RTX 4090 and a DualShock 4. **AMD and Intel graphics cards, older NVIDIA cards, other
controllers and Windows 10 are not tested yet**, and reports about them are the most useful ones.

## What you need

- 64-bit Windows 10 or 11
- a processor with FMA3 (Intel Core since 2013, AMD since 2012)
- a graphics card with Vulkan 1.3 and its newest driver
- 16 GB of free space
- your own dump of the cartridge (`.xci`) and of the v1.2.0 update (`.nsp`), and the keys of your own console (`prod.keys`)

## Installing

**[Download the latest build](https://github.com/startuga/project-little-angels/releases/download/latest-build/Project-Little-Angels.zip)**,
which GitHub makes from each new commit. The automatic tests passed, but nobody has played it yet, so something may be broken. Or
[build the package](#building) yourself. Then:

1. Unpack it, open `Project Little Angels.exe` and choose **INSTALL**. The program is not signed, so Windows may say that it does not know
   who made it.
2. Choose your three files and a folder. They can also be dragged onto the window.
3. Wait while the game is extracted, translated and compiled. All of it happens on your PC.
4. Choose **PLAY**. The launcher in the folder of the game does the same from then on.

With a newer version of the package, **REBUILD** brings the installed game up to date without asking for the files again. Saves and
options stay.

The packages of earlier commits are kept for 90 days in
[Actions](https://github.com/startuga/project-little-angels/actions/workflows/build.yml): open a run and look for Artifacts (you need a
GitHub account). When you report something, say the version. It is at the bottom of the launcher and at the top of `b2recomp.log`.

## Building

You need [CMake](https://cmake.org) 3.24 or newer, [Ninja](https://ninja-build.org), Git, and
[llvm-mingw 20261215](https://github.com/mstorsjo/llvm-mingw/releases/tag/20261215) (`llvm-mingw-20261215-ucrt-x86_64.zip`). Unpack it
in a folder called `ferramentas` next to the one of the repository:

```
some folder/
├── ferramentas/llvm-mingw-20261215-ucrt-x86_64/bin/…
└── project-little-angels/
```

Then, in the folder of the repository:

```powershell
cmake --preset mingw-release
cmake --build --preset mingw-release
ctest --test-dir build/mingw-release --output-on-failure
cmake --build --preset mingw-release --target b2_package
```

The first command downloads SDL 3, volk and the Vulkan headers. The last one makes `build/mingw-release/b2recomp-setup`, with the
launcher and everything it needs to install the game. The preset `clang-release` builds the same code with the Clang of LLVM and the
Windows SDK, which is handy for development. GitHub builds both and runs all the tests after each change.

## Where things are

| Folder | What it has |
|---|---|
| `src/loader`, `src/analysis`, `src/aarch64` | Reading the program of the game and its instructions |
| `src/recomp` | The translation to C++, and the list of the few changes to the game |
| `src/runtime`, `src/hle` | What the translated game runs on: processor state, memory and the functions of the console |
| `src/gfx` | Graphics: commands and shaders of the console to Vulkan, HDR, upscalers, ambient occlusion |
| `src/platform`, `src/menu` | Window, controllers, sound, settings file and the menus |
| `src/install`, `src/tools` | Installer, launcher and command line tools |
| `profile` | What the program does most while you play, only as counts, so that the compiler makes that faster |
| `tests` | Automatic tests. They do not need the game |

The [technical notes](docs/notas-tecnicas.md) (in Portuguese) explain how each option works and why it was made that way.

## License and credits

The code of this project is under the [GNU General Public License v3.0](LICENSE). Parts by others keep their own licenses:

- [XeGTAO](https://github.com/GameTechDev/XeGTAO) from Intel, ported to GLSL (MIT, [text](licenses/XeGTAO.txt))
- headers of the [FidelityFX SDK](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK) from AMD (MIT, [text](licenses/FidelityFX.txt))
- [SDL 3](https://github.com/libsdl-org/SDL), [volk](https://github.com/zeux/volk) and
  [Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers), downloaded when building

The files of DLSS, FSR and XeSS belong to NVIDIA, AMD and Intel and are not included. The launcher downloads the one you choose from its
official repository, after showing you its license.

This project is made by fans. It is not affiliated with, or endorsed by, Nintendo, PlatinumGames or SEGA. Bayonetta and all other
trademarks belong to their owners.
