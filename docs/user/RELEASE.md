The second beta of AnyPSP, which turns PSP games into native Windows programs. **This is a beta**: some games play, many have errors.

**How to start:** download `AnyPSP-…-windows-x64.zip`, unpack it, and start `anypsp-launcher.exe`. There is nothing to install, and
Visual Studio is not needed: a compiler is in the ZIP file. Choose *Add a folder* with your own games, then *Build*. That takes from
half a minute to a few minutes for each game, once.

## New since the first beta

- **Sound** no longer crackles in scenes that are a lot of work to draw.
- **Pictures**: scenes that a game paints in the background are sharp, too. Places, colors, lights and textures are worked out like on a PSP:
  all 136 drawings that are compared exactly with recordings of a real one match.
- **3D math** gives a PSP's results to the last bit.
- **Games start sooner** from the second start on, as their compiled shaders are kept.
- **Texture packs** load in the background, so the picture stops less.
- **More of the PSP's own functions** are real: settings, folders, drives, memory, clocks. 645 of 746 recordings of a real PSP match.

**You have the first beta?** Unpack this one into a new folder and start it. Your list of games, saves and settings are kept. Choose
*Build again* for every game, or it goes on without these changes.

## Good to know

- **Windows may warn you**, because the program is new and not signed. This file was built by GitHub from the source code of this tag.
- **You need your own games.** There are no games, no files from Sony and no keys in here. Most discs are encrypted: they also need a
  decrypted copy of their program, made from your own game. The launcher says so, and the
  [guide](https://github.com/giogosgame8/AnyPSP/blob/main/docs/user/USAGE.md) explains it.
- Windows 10 or 11 with 64 bits. A graphics card with DirectX 11.3 makes it much faster.
- Is it slow? Choose a lower sharpness in *Settings*, above all while another game or a video uses the graphics card.
- [Which games were tried](https://github.com/giogosgame8/AnyPSP/blob/main/docs/user/GAMES.md), and where to
  [report a problem](https://github.com/giogosgame8/AnyPSP/issues)

Much of AnyPSP was written with the help of an AI. Want to help? See
[the README](https://github.com/giogosgame8/AnyPSP#help-wanted); for that, you build it from the source as before.
