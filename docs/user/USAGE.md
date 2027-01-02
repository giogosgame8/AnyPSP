# AnyPSP Usage Guide

## The Launcher (Windows)

`anypsp-launcher` shows your games in one window, with the pictures and titles from their discs. Choose *Add a folder* and pick
the folder with the images (`.iso` or `.cso`) of your own games; it also looks into the folders directly in it.

The program on most discs is encrypted. AnyPSP has no keys and cannot decrypt it, and the launcher says so for each game that
this concerns. Such a game needs a decrypted copy of its program (`EBOOT.BIN`) that you made from your own game. Put it beside the
disc image, with the same name and the ending `.elf`, `.prx` or `.bin`: `My Game.iso` and `My Game.elf`. Then press `F5`.

Homebrew is found, too: every folder in yours that has an `EBOOT.PBP`, and with a whole memory stick those in its `PSP/GAME`. Building
such a game copies the files of its folder, because it may change them; *Build again* also takes over files that are newer in your
folder.

*Play* starts a game. The first time it has to be built, which takes from half a minute to a few minutes; other programs keep priority
over that. The [download](https://github.com/giogosgame8/AnyPSP/releases) has all that is needed, in its folder `compiler`. A launcher
that you built yourself has no such folder. It needs the source code of AnyPSP where it was built from it, `anypsp-recomp` beside it,
CMake and Visual Studio 2022 with the C++ tools. A game remembers the code that it loaded while you played, and *Build again* makes that code fast, too.

To find a game, just type: the window then only has the games with these words in their title, number or file name. *Favourite* puts a
game in front of the others, and *Order* changes between the name and the game that was played last. *Build all* builds every game that
can be built and is not yet, one after another; *Stop after this* ends that. You can play a built game meanwhile, and the next build
starts when you have left it.

*Settings* are for one game each. They are the ones of `anypsp.ini`, see [Playing](#playing). *Use these settings for all games*, chosen
twice, gives them to every game in the window and to those that you add later. *Keys and buttons* shows what does what: choose a line
and press the new key or gamepad button within 6 seconds. It replaces the old one of the same kind, and whatever else used it loses it.
`Delete` takes all keys from a line.

*Cheats* lists the cheats of a game and switches them on and off. AnyPSP brings none. Put them, in the format of CWCheat, into a file
`cheats.ini` in the game's folder (beside `anypsp.ini`), or put a collection for many games as `cheat.db` beside the built games. They
count from the next start and only fit exactly one version of a game. They can damage saves, so keep a copy. Codes that change the
program itself work too, but the changed part runs more slowly. Lines that AnyPSP does not know make a cheat unusable; choose it to
see why.

| | Keyboard | Gamepad |
|-|----------|---------|
| Choose a game or a setting | Arrow keys | Directional pad or stick |
| Play | `Enter` | Cross (A) |
| Settings | `Tab` | Triangle (Y) |
| Back | `Escape` | Circle (B) |
| Back from a search to all games | `Escape` | Circle (B) |
| Favourite, or not any more | `F2` | |
| Order by name or last played | `F3` | |
| Look for games again | `F5` | |
| To the buttons around the games, like *Insert disc* and *Build again*, and back | `F6` | Square (X) |

There are two ways to play. *Play* on a game starts it at once. *Play* on *PSP menu*, which needs the firmware of your own PSP (*Add PSP
firmware*), starts the whole PSP: its Game column has the disc that you put in with *Insert disc* on a game, or *Change disc* on the
menu, and the menu comes back when you leave the game. As in a PSP, one disc is in it at a time, and a change counts from the next start.

Both ways use one memory stick: a save from either is in the other, and *Saved Data Utility* in the PSP's menu lists, copies and deletes them all.
Before this, each game had a memory stick of its own. The launcher copies what is on those to the shared one, once, and leaves the
old files where they are (`anypsp_root/ms0`). Games that were built earlier have to be built once more.

When a game stops because AnyPSP lacks one of the PSP's functions, the launcher shows its name.

Nothing is written into the folders with your games. Built games, the list of folders and the PSP that all games share are in `%LOCALAPPDATA%\AnyPSP`, or
beside the launcher if there is a file `folders.txt`, with one folder in each line. The PSP is its folder `anypsp_shared`: `ms0` is the memory stick, and `flash0` and `flash1` are
the PSP's own files and settings. Folders of these names that lie elsewhere, like a copy of your real PSP, are never changed. One exception: a folder with a single disc, a
single program and an `anypsp_root` is taken as a game that was built by hand, and keeps its settings there.

## Inspecting an ELF / PRX

```bash
anypsp-recomp input.elf --inspect
```

Prints ELF header details, program segments, `sceModuleInfo` metadata (if present), and all imported/exported library names and NIDs.

## Recompiling to Native C++20

```bash
anypsp-recomp input.elf --out ./recomp_out --emit-report
```

Generates:
- `recomp_funcs.hpp` — declarations for every discovered `func_XXXXXXXX(anypsp::CpuContext*)`
- `recomp_funcs.cpp`, `recomp_funcs_2.cpp`, ... — lifted C++20 implementations, about 1 MB each, so that large programs compile in parallel
- `main.cpp` — runtime bootstrap harness that loads ELF segments into `GuestMemory`, registers dispatch entries & NID handlers, and invokes the entry point
- `CMakeLists.txt` — build file linking against `anypsp_runtime` and `anypsp_prx`
- `recomp_report.json` (when `--emit-report` is passed) — summary of discovered functions, imports, and unimplemented/fallback instructions

The input can be:

| Input | What is used |
|-------|--------------|
| `.elf`, `.prx` | The file itself |
| `EBOOT.PBP` | The program inside. Copy the other files of its folder to `ms0/PSP/GAME/HOMEBREW` in the root folder |
| `.iso`, `.cso` | `EBOOT.BIN`, or `BOOT.BIN` when the first is encrypted, or a [decrypted file beside the image](#the-launcher-windows). The generated program uses the image as its disc |

Homebrew whose `PARAM.SFO` has `MEMSIZE` gets the memory of a PSP-2000 (52 MB for programs instead of 24 MB). For an `.elf` or
`.prx` file, which has no such file, `--large-memory` does the same.

AnyPSP cannot decrypt anything and has no keys. When a program is encrypted, `anypsp-recomp` says so; use a decrypted
copy that you made from your own game. Other encrypted modules on a disc are skipped, so a game that keeps its own code in them will not work.

Build and run the generated project:

```bash
cmake -S recomp_out -B recomp_out/build -DANYPSP_SOURCE_DIR=<path to AnyPSP> -DANYPSP_BUILD_TESTS=OFF -DCMAKE_BUILD_TYPE=Release
cmake --build recomp_out/build --config Release
./recomp_out/build/recompiled_app
```

Options of the generated program:

| Option | Effect |
|--------|--------|
| `--root <dir>` | Folder that holds `ms0/` and `disc0/` (default: `anypsp_root`, created if missing) |
| `--system-folder <dir>` | Takes `ms0/`, `flash0/` and `flash1/` from this folder, so that several programs share them. `ms0/PSP/GAME/HOMEBREW` and the settings stay in the root |
| `--disc-game <file>` | For the PSP's menu: the built program of the disc. The file has the program in its first line and one of its arguments in each further line |
| `--disc <file>` | Use an ISO or CSO image of your own disc as `disc0:`. `disc0.iso` or `disc0.cso` in the root folder is used without this option |
| `--window` | Show the screen in a window (Windows only). Keys and other settings: see [Playing](#playing) |
| `--full-screen` | The same, filling the whole screen |
| `--osk-text <text>` | What the on-screen keyboard returns when there is no window to type in |
| `--confirm-deletes` | Without a window, also confirm questions about deleting saves (otherwise they are cancelled) |
| `--dump-frame <file.ppm>` | Save one frame as an image |
| `--max-vblanks <n>` | Exit after `n` screen refreshes |
| `--report <file.json>` | When the program ends, write which system functions it called and which code was interpreted |

## Playing

| PSP | Keyboard | Gamepad (Xbox names) |
|-----|----------|----------------------|
| Directional pad | Arrow keys | Directional pad |
| Stick | `I` `J` `K` `L` | Left stick |
| Nothing, until you choose it | | Right stick: four buttons, for example for turning the view |
| Cross / Circle / Square / Triangle | `Z` / `X` / `A` / `S` | A / B / X / Y |
| L / R | `Q` / `W` | LB or LT / RB or RT |
| Start / Select | `Enter` / `Space` | Start / Back |

| Key | Effect |
|-----|--------|
| `F11`, `Alt+Enter` or a double click | Full screen without borders, and back |
| `F9` or `Pause` | Pause. Time in the program stands still |
| `F7` / `F8` / `F6` | Quieter / louder / sound off and on |
| `F12` | Saves the picture as a PNG file in the folder `pictures` beside `anypsp.ini`, with the pixels that the graphics card drew |
| `F5` | Another disc, for games on several discs. Press it when the game asks for the next disc, and choose its image |
| `F4` / `F3` | Twice as fast / half as fast, and normal again. `fast_speed` and `slow_speed` set other values |

All time in the program changes together with the speed: the game, its sound (which gets higher or deeper), and its clock.

The first start with a window writes `anypsp.ini` into the root folder. All keys and gamepad buttons can be changed there (or in the launcher), as well
as the volume, the size of the window, full screen, whether the picture is only enlarged by whole numbers, the dead zone of the
stick, and whether the program pauses while another window is active (it goes on unless you change it, but takes no keys then).

The graphics card draws if it can (Direct3D 11.3 with rasterizer ordered views). If a picture looks wrong, try
`use_graphics_card = no` in `anypsp.ini`: the CPU then draws, more slowly.

With the graphics card, games are drawn with more pixels than a PSP has. `sharpness = auto` takes what the window shows, up to
4 times in each direction; 1 to 8 set it by hand. If a game is slow, try 2 or 1: 6 and 8 are too much even for a fast card.
Flat pictures such as menus and videos keep the pixels they were made with. `smooth_colors = yes` leaves out the dots that games
draw because the PSP has few colors, and that flicker on a PC screen.

These can make games look better than on a PSP. They need the graphics card and are off until you choose them:

- `smooth_edges = yes`: slanted lines without steps. Small writing gets a little softer.
- `clear_textures = 2` to `16`: roads and walls stay clear in the distance.
- `better_enlarging = yes`: follows the lines of the picture when the window has more pixels than it.
- `crispness = 1` to `100`: more contrast between neighboring pixels.
- `shaded_corners = 1` to `100`: 3D scenes get darker where things meet, for example at the foot of a wall.
- `shadows = 1` to `100`: things in 3D scenes throw shadows, away from the light of the game. That works only in games that set a light
  which shines from one direction, like the sun, and only things in the picture throw one. Games that already draw or paint shadows then
  have both.
- `glow = 1` to `100`: bright places of 3D scenes, such as the sky or lamps, shine into the dark ones around them. Speed, lives and other
  things on top stay as they are.

In the launcher's settings, a preset sets them together with the sharpness: As on a PSP, Sharp (what a new game has), Enhanced and
Maximum. A game that was built with an older AnyPSP needs `Build again` for them.

Xbox controllers and others that Windows offers through XInput work, and so does the DualSense of the PlayStation 5, by USB or
Bluetooth: its buttons are the ones of the PSP, with Options as Start and Create as Select. Others need a program that translates them.

### Texture Packs
PNG, JPEG or DDS (BC1 to BC3) files in the folder `textures` in the root folder take the place of the game's textures (Windows only). A file has the name of
the texture that it replaces, and 1, 2 or 4 times its size in both directions; folders inside of `textures` are fine.
They are read while the game goes on, so a texture can show as the game's own for a moment first. To make a
pack, set `save_textures = yes`, play, and find the game's textures with their names in `textures/saved`. Nothing in `saved` is used
for playing, so copy what you change to another place in `textures`. The first 5000 textures of a run are saved; videos can use that
up. A texture that the game draws itself, such as a mirror, cannot be replaced.

The saved textures belong to the makers of the game: do not share them.

### Messages and Saves
Messages, save lists and the on-screen keyboard appear over the picture. Type the keyboard's text with the
gamepad as on a PSP (press Cross on a key until the right letter comes, then R; Start when it is done; Select changes between
letters, numbers, web addresses and the full-size keyboard), or on the
computer's keyboard and confirm with `Enter`, or cancel with `Escape`. Without a window a dialog confirms
itself after about two seconds, except when it asks to delete something.

The keyboard is drawn with the PSP's own pictures and font when the shared folder (without the launcher: the root folder) has these files from your own console: `flash0/font/ltn0.pgf` (also
`jpn0.pgf` and `kr0.pgf` for Japanese and Korean names) and `flash0/vsh/resource/osk_plugin.rco`. AnyPSP comes without them and
then draws a similar keyboard.

In the same way saving, loading and messages look as on a PSP, in the language of the system settings, with `flash0/font/ltn0.pgf` and
`savedata_utility.rco`, `system_plugin.rco` and `system_plugin_fg.rco` in `flash0/vsh/resource`. Without them AnyPSP shows a plain box.

Saves are in `ms0/PSP/SAVEDATA` in the root folder. They are not encrypted, so they cannot be
exchanged with a real PSP or with other emulators.

## Multiplayer
Programs that run on the same computer find each other over ad hoc, like PSPs in the same room: up to 8 at a time. Start each
player's program, then make a group in one and join it in the others, as on a PSP. There is nothing to set up.

To play with other computers in the same home network, switch on "Multiplayer between computers" in the launcher's settings, or write
`home_network = yes` into `anypsp.ini`, on every computer and for every program that takes part. Windows then asks once per program
whether it may use the network: allow it for private networks. Everybody in the same network can join, and nothing is encrypted, so
leave it off in networks of strangers. This has been checked with recordings of two PSPs between two addresses of one computer, and with
messages that get lost on the way, but not yet with two real computers.

On one computer it has been checked with recordings of two PSPs and with the start of a race between two copies of Ridge Racer 2, each in its own
folder with its own saves.

`ANYPSP_ADHOC=off` switches the wireless switch off for a program. `ANYPSP_ADHOC=<port>` makes it use that UDP port and the 7 after
it (normally 27312 to 27319), so that only programs with the same number see each other. They listen on this computer only,
unless `home_network` is on. `ANYPSP_HOME_NETWORK=on` or `off` decides that for one start.

## Internet
Games cannot use the internet until you allow it: "Internet for the game" in the launcher's settings, or `internet = yes` in
`anypsp.ini`. The game then finds one access point, called AnyPSP, which stands for this computer's connection. It can also reach
the other devices of your home network, and when it waits for others, Windows may ask whether to let them in. Most games' own
servers are gone; what works is what still answers.

`ANYPSP_INTERNET=on` or `off` decides for one start. With `ANYPSP_INTERNET=here` the network is only this computer, and up to 8
programs in it can find each other.

## Saving a Picture
Set `ANYPSP_SAVE_FRAME=<vblank>:<file>` to write the picture shown at that vblank (60 per second) as a BMP file and end the
program. It works without a window, for example to compare what a program draws before and after a change:

```bash
ANYPSP_SAVE_FRAME=120:frame.bmp ./my_program
```

Several pictures are separated by commas; the program ends after the last one. `ANYPSP_PRESS=300:start,400:cross` presses
buttons at these vblanks, for a tenth of a second each, with the names that `anypsp.ini` uses. When a program starts another one,
both go on counting.

`ANYPSP_SHARPNESS=<1 to 8>` saves it as the graphics card draws it, with that many times the pixels, and `ANYPSP_LOOK=1,40,16,50,50,25`
with it sets `smooth_edges`, `crispness`, `clear_textures`, `shaded_corners`,
`shadows` and `glow`.

## Programs That Start Other Programs
Collections and some demos start a second program from their own files. That works, but the second program runs in the
interpreter, which is slow, and AnyPSP prints a line like this:

```
[AnyPSP] ms0:/PSP/GAME/HOMEBREW/game2.elf runs in the interpreter, which is slow. Recompile it and put it here to make it fast: programs/323B9B5702692A1B.exe
```

To make it fast, recompile and build that file like any other program, and copy the result under the printed name into a folder
`programs` next to the first program.

## The PSP's Own Menu

The menu (XMB) is Sony's program and not part of AnyPSP. With the firmware of your own PSP, version 6.61 and already decrypted, it runs
like any other program. AnyPSP contains no keys and cannot decrypt the files. The first start asks for language, time zone, clock and
nickname, like a new PSP.

### Adding your firmware

Games and homebrew do not need this, only the menu does.

1. Make a **decrypted** copy of the firmware of your own PSP. A plain copy of its flash memory is encrypted. A PSP that runs homebrew
   can make a decrypted one with a homebrew tool for this; AnyPSP does not come with one.
2. Put it on your computer. The copy has a folder `flash0` with the system and a folder `flash1` with the settings. Some tools call
   them `F0` and `F1`. `flash1` may be missing; the menu then starts with new settings.
3. In the launcher, press *Add PSP firmware* and choose the folder that has these two in it. The launcher only reads your files.
4. It tells you whether everything is there. Then *PSP menu* is in the list. Press *Build*, then *Play*; the menu works with copies of your
   files. After the first run, *Build again* makes it faster, because it then also translates the parts that the menu loaded.

| The launcher says | What to do |
| --- | --- |
| There is no PSP firmware in this folder | Choose the folder that contains `flash0`, not one further out or another one. |
| Files are still encrypted | The copy was made without decrypting. Make it again with a tool that decrypts. |
| Things are missing | Only a part was copied. Copy the whole `flash0`. |
| Files cannot be read | They are damaged or still packed. Make the copy again. |
| Only 6.61 has been tried | You can try it, but another version of the firmware may not work. |

The check looks at the start of each program that the menu uses. It does not notice when a file is damaged further inside.

### Building it by hand

```bash
anypsp-recomp flash0/vsh/module/vshmain.prx --out ./menu
```

Build this like a game, and put copies of the firmware's folders next to the program, as `anypsp_root/flash0` and
`anypsp_root/flash1`. The menu writes its settings to `flash1`, so never use your only copy. When `flash1/registry` has no files, the
menu creates new settings.

The folder `anypsp_root/ms0` is the memory stick. Photos go into its `PICTURE`, music into `MUSIC`, videos (MP4) into `VIDEO`, and saved
games are in `PSP/SAVEDATA`.

A playlist is a text file with the ending `.m3u8` in `PSP/PLAYLIST/MUSIC`, with one song in each line, such as `\MUSIC\Song.mp3`. Its songs have
to be in `MUSIC`; the menu does not accept those in `PSP/MUSIC` here.

What you choose in the menu's settings also counts for your games: language, nickname, date and time format, and time zone. Games that were
built with an older AnyPSP need *Build again* for that.

Setting the clock there does not change that of your computer. To go back to the computer's time, delete `anypsp_clock.txt` in
`flash1/registry` of the shared folder (without the launcher: of the menu's `anypsp_root`).

With the launcher, *Insert disc* is all you need: the game runs as its built program. Without the launcher, give the menu a disc with `--disc <image>` and start the game from the Game column. A game runs in the interpreter, which is slow,
until its recompiled program is given with `--disc-game` or is in `programs`; the console window shows the file name it needs. HOME (the key Home, see `anypsp.ini`) asks
whether to quit the game, and the menu comes back.

What works: the columns, choosing a color in the theme settings, photos, music, videos, the list of saved games with those of all games, and starting a game and
leaving it. What does not: homebrew is shown but refused by the menu, so start it from the launcher; files with copy protection; UMD
videos and music; formatting the memory stick, which would delete the files in your folder. The internet browser works for pages on the memory stick (`file:/page.html`) and, when you allow the internet (see
"Internet"), for web sites, with `https` on Windows only. Many sites of today are too much for a browser of 2005. Functions that AnyPSP does not have are named once in the
console window and then do nothing. The menu shows a readable `flash0/vsh/etc/version.txt` as its version.

## Finding Out What a Program Still Needs
```bash
./my_program --report run.json
python tools/run_report.py run.json
```

The second command lists the functions the program called that are only stubs. When it says that places in the code were
interpreted, which is slower, recompile the program with what the run found:

```bash
anypsp-recomp input.elf --out ./recomp_out --entries run.json
```

A run only reports what its own build lacked. To recompile again later, keep the reports of all runs in one folder and give that
folder to `--entries`.

When a program stops or waits forever, `ANYPSP_TRACE_CALLS=<file>` writes down each function that it calls: from where, the first
six arguments, text that they point to, and the result. The last lines show what it did before it stopped. This makes the program
slower. `ANYPSP_WATCH=<address>` also tells between which calls the four bytes at an address change. After an invalid memory access
the program's memory is in `<file>.memory` (Windows). `ANYPSP_TRACE_GFX=commands` prints each graphics command.

### Programs that load more code

Many games keep part of their code in PRX files (modules), or read it over older code (overlays). This code runs in the
interpreter, until you recompile it together with the program:

```bash
./my_program --keep-modules ./modules --report run.json
anypsp-recomp input.elf --out ./recomp_out --modules ./modules --entries run.json
```

The first command saves each module that the program loads, with the address it got in its name, and other code that was
interpreted. Only parts of the game that you reached are saved. Play further with the same folder and recompile again to add
more. Native code of a module is only used when it is loaded at the same address again; one that gets several addresses is
saved and recompiled for each of them. The saved files are parts of the game: keep them to yourself.

## Running Diagnostics

```bash
python tools/diagnostics.py summary docs/run-report-fixtures/stop-missing-nid.json
python tools/diagnostics.py summary docs/run-report-fixtures/stop-missing-nid.json --json
```
