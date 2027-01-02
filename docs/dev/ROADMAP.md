# Roadmap

> Status: 2027-01-02 (`main`). NID/opcode counts come from
> `tools/progress.py`; VSH-trace counts come from `tools/vsh_trace_report.py` run on a
> real VSH session capture (66 modules, 124 import libraries, 1,989 unique import NIDs).
> The raw trace log is **not** committed - only public interface/NID observations are.

## What is next (2027-01-02)

The plan in one list, in this order. Steps 1 and 2 come first because everything after them only makes something nicer that already
works. The details are in the sections below.

**Works today:** 19 of the 20 commercial games whose program can be read without keys reach their menus or first scenes, and a whole
race of Ridge Racer 2 was played. The graphics card draws, there is a launcher, and the PSP's own menu runs. Nobody has played a game
from start to end ([state of each game](../user/GAMES.md)).

- [x] **1. Finish the PSP's own menu** (block 6), as far as it can be tested
  - [x] Change the settings and see that they have their effect and are still there after a restart (2026-12-29)
  - [x] Playlists (2026-12-29)
  - [x] UMD videos are recognized and the menu's player opens (2026-12-30). Playing one is untested without a film
  - [x] The functions that the menu asked for, where public sources explain them (2026-12-30)
- [ ] **2. Games from start to end** (block 1, the most important one)
  - [ ] Play all 19 further than their first scenes, and write down for each one where it stops. Done once for 17 of them
    (2027-01-01), for a few minutes each with sent key presses: all 17 reach the game itself. Left:
    Ridge Racer 2 (winning, the replay, later races) and PaRappa, which stops after its first lesson
  - [x] What that showed, fixed for all games (2027-01-01):
    - Programs that rewrite their own code tell only the processor, with its `cache` instruction. AnyPSP ignored it, so Tony Hawk's
      Underground 2 drew no floors and walls. Changed code is now noticed line by line, and everywhere when a program invalidates
      as much as the PSP's whole code cache (16 KB).
    - Textures that are wider than their rows in memory: a PSP reads on in the following memory, AnyPSP left that part empty. The film
      grain of Silent Hill Origins showed as stripes. Rows also begin every 16 bytes or a multiple of it, as in PPSSPP.
    - The saving window tells when it is done or found nothing, and is closed with the back button.
    - Corners of shapes are placed on sixteenths of a pixel.
  - [x] Why Family Guy shows fewer pictures a second than other games (2027-01-02). The computer is not the limit: it gets through the
    menu and first scenes twice as fast as needed, and about half of that time goes into moving and lighting vertices. The game moves
    most of them with 8 bones and 4 lights each, for which a PSP's graphics chip would need about 35 ms a picture in its menu, and
    AnyPSP lets the game wait as long. How fast it ran on a real PSP is not known
  - [x] Draw exactly like a PSP (2027-01-01). All 136 drawings of the `gpu/exact` recordings match to the last bit, on the processor and on
    the graphics card at the PSP's own sharpness (62 before): places on the screen, color, fog, depth and textures along a shape,
    cutting at the near side, smaller copies of textures, lights, lines, curved surfaces, and pixels past the width of a row. The
    rules are those that the author of PPSSPP's software renderer measured on a PSP. 1,000 random pictures are the same on both, too.
    Four `gpu` tests are left: three need the 4 MB of video memory of later models, one shows a PSP's processor cache
  - [x] Memory that a game uses with 16-bit and 32-bit pixels in turn (2027-01-01). Both were drawn in one go when their rows had the same
    length, and the graphics card then mixed up what came first. 40 of 1,000 random pictures had wrong spots, now none
  - [x] The vector unit, which games use for 3D math, gives a PSP's results to the last bit (2027-01-01): reciprocals, roots, sines,
    powers, logarithms and dot products. Two of five dot products were off by one in the last bit before. The rules were measured by
    the people of PPSSPP. Dot products take as long as before. Games have to be built again to get them
  - [x] Games start about 3 seconds sooner from their second start on (2027-01-01). The graphics card's programs were compiled anew each
    time. Now they are kept in `shaders.bin` beside `anypsp.ini`, which can be deleted at any time
  - [x] 16 games ran for 14,000 screen refreshes each, about 4 minutes, with sent key presses (2027-01-01). None stopped or complained.
    Once more with the exact lights, lines and textures (2027-01-02): the same, and their pictures look as before or better
  - [x] Functions that differed from a real PSP (2027-01-02), found with its recordings (645 of 746 match now, 635 before):
    - The registry has a PSP's real folders, entries, sizes and error codes. AnyPSP had made up some of the folders, so programs
      that look for a setting where it belongs found nothing.
    - A message pipe without a buffer: a thread that takes "what is there" now takes from all threads that wait to send. Before, it
      got one piece and the rest was given to the wrong thread.
    - Memory pools: when a thread gives up waiting, the next one in the queue gets its block at once.
    - The kernel's copy function goes from the start to the end, which shows when a program copies memory onto itself.
    - The contexts of the MD5, SHA-1 and random number functions have the same contents as on a PSP. Also the weekday of impossible dates,
      clock times without seconds, alarms in the far future, and the C library's time with a bad address.
    - `sceIoAddDrv` and `sceIoDelDrv`: programs can add drives of their own, whose files are their own functions. Written after the
      kernel's documentation in [uOFW](https://github.com/uofw/uofw). The test `io/iodrv` still differs, and has to: its expected
      output cannot come from a PSP, since a drive that fails to start is not added there
    - Every thread has its own current folder, and none until it chooses one: a file name without a drive then gives error 8002032C.
      All threads shared one folder before, which started in the program's own. uOFW and PPSSPP agree on this. Also
      `sceIoChangeThreadCwd` and `sceIoGetIobUserLevel`
    - `sceIoAssign` and `sceIoUnassign` did nothing. Now a program can take a name such as `flash0:` away and give a device another one
  - [x] More functions do what they say (2027-01-02), each after a public source (uOFW, PPSSPP, JPCSP, PSPSDK). Many counted as done
    before but gave fixed or made-up answers. Where no source explains a function, it is an honest gap again:
    - Changing the disc: games are told that the old disc went and the new one came. The button for it in the window is still missing
    - Battery, idle timers and power modes; the PSP's four hardware timers; modules that are loaded from memory or by the kernel, and
      the kernel's list of them; the kernel's memory blocks
    - Sound and video: subtitles and user data in film streams, the kinds of pictures in a stream, microphone settings
    - The PSP's windows for installing game data, joining a group and taking pictures
    - Saves: a game also gets the pictures and the sound of a save that it has room for, and data that does not fit counts as broken
    - Web connections that stay open for the next request, and websites that ask for a name and a password
    - Commands for the memory stick and the disc drive, the times at which the clock was set, and network modules in the kernel's list
    - Names for about 3,100 more function numbers, and 32 numbers that pointed to the wrong function
    - A bug that this work found: a game that allows or forbids changing the disc had 220 bytes of its own memory overwritten. The
      kernel's structures were at fixed places there and are now in the kernel's memory. 0.1.0-beta.2 seems to have the fault, too
    - Jumps in the slot after another jump, and calls with data behind them, run as on a PSP
  - [x] Looked for whole libraries that are missing (2027-01-02), against the imports of 19 games, the menu's trace and the public lists
    of uOFW, PPSSPP, JPCSP, PSPSDK and psplibdoc. Games and the menu: none, although many of the menu's are known by name only. Of 54
    that AnyPSP does not know, 21 are only for Sony's updater and 33 for homebrew and plugins, which mostly bring them along. One is worth
    building: `MediaEngine`, with which the homebrew DaedalusX64 runs its own code on the PSP's second processor. AnyPSP does not run
    a program's code there yet
  - [x] Ad hoc multiplayer on one computer with a PSP's times (2027-01-02). A message is 2 ms in the air, half of the shortest way there
    and back that was recorded. Games that wait for each other in every picture run at 51 to 59 steps a second instead of 26; a PSP
    does 47 to 51. One thing is different on purpose: when it cannot be an answer, a message on the same computer can be read earlier,
    because the two programs share a clock and could otherwise miss each other in every picture
  - [ ] Left open by this work:
    - The button that changes the disc, and a program that starts another one after a change begins with the first disc again
    - Whether kernel programs may give a thread a priority outside 8 to 119 later on; the recording only shows it for new threads
    - Unknown functions that a game calls are in the log, but not in the report at the end of a run
    - `longjmp` after a jump that also stores the way back; installing large game data without reading each file whole
    - How the windows for installing and for groups look on a PSP; the sources do not show it
    - `sceHttp`: the program's function for redirects is not called, because only the PS Vita's headers have its arguments. Passwords in
      the "Digest" way are missing. That a negative answer to the question for a password means "none" is assumed
    - The alarm of `sceRtcRegisterCallback`; the color table of `sceMpegBase` AC9E717E, whose layout is not known
  - [x] Lights cost about a quarter less time when the processor draws (2027-01-02): 20,000 corners with 4 lights take 14.2 ms instead of
    19.3, with the same pictures
  - [x] Textures as a PSP reads them (2027-01-01), checked against recordings of a real PSP. Which smaller copy is drawn goes by the
    distance and by the size of the texture on the triangle, no longer by the angle it is seen at. Mixing neighbouring texels drops
    the same remainders, and smaller copies can have their own palette. Both ways of drawing give the same bits
  - [x] How long the graphics chip needs (2027-01-01). Drawing itself is still done at once, but a game learns of its end when a
    PSP would be done, and sees the chip at work until then. The times come from measurements on real PSPs: vertices of each format,
    light, bones, curves, filling, textures and palettes ([PSPBench](https://github.com/SandstoneDev/PSPBench)), full-screen pictures,
    clearing and copies of memory (pspautotests, with results that [PPSSPP](https://github.com/hrydgard/ppsspp) documents). The film
    picture of Star Wars: Lethal Alliance takes 8.71 ms here and 8.65 ms on a PSP. Not in it, for want of measurements: main memory that
    is slower while the processor and the sound use it, very small triangles with textures, and several lamps at once (estimated)
  - [x] Crackling sound (2027-01-01). A long list of drawing commands kept the computer busy for 18 to 30 ms in one go, and threads that
    play sound got no turn. Lists are now drawn in turns of 0.4 ms, and more important threads go first. Missing sound in 15 seconds at
    normal speed: Spider-Man 3 from 6.3 seconds to 0.03, Midnight Club 3 from 5.6 seconds to none. Measured by counting, not by ear.
    Running as fast as the computer can, without waiting for the clock, LEGO Batman still had gaps of 0.9 seconds in 19. At normal speed
    it has none in 15 seconds, and neither has LEGO Indiana Jones
  - [ ] Try the games that need this time. None of them has been played yet: the Gundam Battle games, Rewrite, Patapon 2
  - [ ] Fix what stops them, in general and never for a single game. Missing functions (tasks 27, 28, 30, 31) are done when a game asks
    for them
  - [ ] Compare pictures and sound with recordings of a real PSP. Wrong pictures seldom come from missing functions; the causes are
    in the graphics or font code, or in damaged files. Known: the text of DDLC-LOVE is wider than its box
  - [ ] Ridge Racer 2, after a report from its first long race (2026-12-30). Its log shows no missing function. Cars that seem to load
    late: from about 57 metres the game itself draws a simple model with a texture of 16 x 16. Whether that model should be as dark as it
    is has not been compared with a PSP. Open: in one screenshot, a few race displays that are drawn one after another
    had every second block of 256 texels damaged, which points to the texture memory of the card drawing and not to the game. It has not
    been reproduced: gaining and losing places up to the first, the finish, 8x sharpness and emptying the texture memory 1,800 times gave clean pictures.
    Comparing the textures on the card with their originals during two races, about a million times, found no fault either, and the
    check does find a texture that is damaged on purpose. The cause is still unknown. The screenshot key (F12)
    now makes the same comparison in every game: `pictures/textures.txt` gets one line for each picture, and damaged textures are
    saved beside it. If the stripes come back, press it while they are visible. "None is damaged" would then mean that the fault is
    not in the stored textures, but in how they are read or drawn. Works with the graphics card drawing only.
  - [ ] The two games that stop: PaRappa in its first lesson, and Avatar before its first picture. Both files seem to be damaged
  - [ ] An encrypted game with the program that its owner has decrypted
  - [ ] New tasks for games (2027-01-02):
    - Reports of the people who try the beta come first
    - Speed. 17 games ran for 6000 pictures each without waiting (GeForce RTX 4070, 2027-01-02). All stayed above the 60 a second of
      a PSP in every eighth of the run, but some only just: Midnight Club 3 62, LEGO Star Wars 2 and Spider-Man 3 63, Indiana Jones
      and Tony Hawk 66, The Simpsons 70, LEGO Batman 74. Short stops are not visible in these numbers, and slower computers have less
      - [x] New shapes go behind the old ones in the card's memory instead of replacing all of it: LEGO Batman 5 to 16 % faster
      - [x] Reading a part of video memory back compares only that part: about 6 % in the menu of Midnight Club 3
      - [x] Video memory is watched in blocks of 4 KB: only those that the program touched are compared, and the card is only waited for
        when it drew there. Midnight Club 3 keeps its display lists in video memory and went from 69 to 123 pictures a second in the
        same scene
      - [x] Up to 8 threads work out vertices and prepare shapes: Midnight Club 3 14 to 17 % faster, LEGO Batman up to 12 %. The
        program's own code stays on one thread, because each step needs the one before, as on a PSP
      - [ ] The graphics chip on a thread of its own, beside the program, as the two chips of a PSP work side by side. Most of what
        keeps the program's thread busy in Midnight Club 3 is drawing. To be careful with: memory that both use at the same time
      - [x] Need for Speed stays at 89 with all of this, which is not a limit of ours: one of its threads asks for its turn in a loop
        until a time has passed, and that time passes as usual when the speed limit is off
      - [ ] Runs that do the same every time, so that two versions can be compared in the same scene
    - Switching between threads. In `threads/threads/terminate` a PSP gets three threads done within 200 microseconds and AnyPSP mostly
      does not; `threads/scheduling/handoff` is 5 to 15 microseconds too slow. Games with many threads may notice
    - Test Drive Unlimited's stop, see "Found while filming it" below
    - A check that runs games by itself for a short time and compares chosen pictures and the missing sound with the last version. The
      recordings do not show when a change damages a game
    - A third beta. The second one seems to overwrite game memory when a game allows or forbids changing the disc
    - `MediaEngine`, so that homebrew can run code on the second processor, after a try whether DaedalusX64 starts at all
- [ ] **3. Everyday use** (blocks 2 and 3)
  - [ ] New tasks for the launcher (2027-01-02):
    - [x] "Change disc" while a game runs (2027-01-02): F5, when the game asks for the next disc. A program that the game starts keeps
      the new disc. Not yet tried with a real game on two discs
    - A button that puts the report, the log and the settings of a game into one file for a bug report, without the user's name,
      folders or game files in it
    - [x] Finding a game (2027-01-02): typing searches, games are in the order of their names or of when they were played last, and
      favourites come first
    - Say what a game does according to the list of games, before somebody waits for its build
    - [x] Build several games one after another (2027-01-02). Tried with three homebrew programs, which took three minutes together
    - A guide for the first start: where games go, what "encrypted" means, and how to choose the keys
    - Unknown functions in the report at the end of a run
  - [ ] After the launcher: the functions that are still missing, those that games use first. Signing in to the PlayStation Network
    and its store come last, since nothing here should depend on Sony's servers
  - [x] The launcher with a gamepad only (2027-01-01): Square goes to the buttons, held directions repeat. Only the window that chooses a folder is from Windows and needs a mouse or keyboard
  - [x] Measure the delay between a button and the picture (2027-01-01). Buttons are read at every vertical blank, and the next sample the
    game gets has them, as on a PSP. A finished picture was on a 160 Hz screen after 5 ms (middle of 816 pictures, 12 ms at most), by
    the times that Windows records. Nothing waits in between, so there is little left to win. The gamepad's own delay is not in it
- [ ] **4. Better than on a PSP** (block 4, and "NVIDIA, AMD and ray tracing")
  - [x] Texture packs that load in the background (2027-01-01): two threads read the files, and the game's own texture is drawn until
    then. In 98 seconds of Midnight Club 3 with 862 detailed pictures of 4 times the size, 2 and 4 pictures of the game came late
    instead of 12 and 7; without a pack it was 4
  - [ ] Smoother pictures as a choice for each game in the launcher: off (as on a PSP, the default), 60 pictures a second, or as many
    as the screen shows. The game keeps its speed, because most games count time in pictures; AnyPSP draws more pictures between two
    of the game's own. First a try with one 3D game. To find out: how much later buttons are seen, and what happens to text, menus
    and fast movement
  - [ ] Wider screens as a choice. First a try with one 3D game: changing the projection that the game gives to the graphics chip,
    which works without knowing the game. To find out: which games then leave things out at the sides, and what happens to flat
    pictures such as speed and lives
  - [ ] DLSS, reflections, ray tracing: only what works without changing every single game
- [ ] **5. Playing over the internet** (block 5). After steps 2 to 4, as the project owner wishes (2027-01-02)
  - [ ] Ad hoc between two real computers in one home network; a second one with Debian is there for it
  - [ ] Together with PPSSPP players, first with PPSSPP's own server at home. Before any public server is used, its owners are asked
- [ ] **6. Linux and Steam Deck**: window, sound, gamepads, and drawing with Vulkan (task 14)
- [ ] **7. Last: the download** (block 8)
  - [x] Building games without Visual Studio, or else nobody can use a download
  - [x] The first beta (2027-01-01): [0.1.0-beta.1](https://github.com/giogosgame8/AnyPSP/releases), built by GitHub from its tag
  - [x] The second beta (2027-01-02): 0.1.0-beta.2, with everything up to then. The public file was downloaded and built and ran a real game with nothing but its own compiler
  - [ ] The full release, together with a short video

**Telling people about it** (wish of the project owner: a post and a video with real recordings). First a devlog that shows how far it is
and looks for people who help (wished for on 2027-01-01; it does not wait for the rest). Then a progress report, when one
game was finished from start to end and a few people played without visible faults. Then the announcement, when the download works
without Visual Studio. The posts say openly that much of AnyPSP was written with the help of an AI, and that it needs your own games.
The rules of each forum are read before posting.

The first devlog (a video of 90 seconds and posts) was drafted on 2027-01-01. The owner decides whether and where it is published.

**Found while filming it (2027-01-01), open:** Test Drive Unlimited stops with a wrong address (0x9B000019) when a new game is
started, overwriting the old save is refused and the game goes on without saving (every time). With "Yes" it goes on. Whether
AnyPSP or the game itself is at fault is not known. The stops of Need for Speed 5-1-0 fit its disc image: three of its 32 compressed
files (all cars) fail their own checksums.

**Needs the project owner**, because a program cannot check it or a file is missing:

- PaRappa: make the disc image again from the disc. The one on the memory card was compared (2027-01-02) and is damaged too.
- Tony Hawk's Underground 2: a new disc image, too. Its second film scene stops the game, and the animation there has single wrong
  bits in the file (2027-01-02). With PaRappa, Avatar and a film of Spider-Man 3 that makes four damaged files on one memory card, so
  the card itself may be failing.
- Avatar, and any encrypted game: a program decrypted on their own PSP.
- Listening to the sound of games, and playing with a real DualSense, also the right stick as buttons.
- An image of a UMD video of their own, to see whether films play in the menu.
- Multiplayer with two real computers in one home network.

## Wishes and features

Later, when more games run (wishes of the project owner):

- [x] **A launcher**: one window with all games and their covers, which builds a game when it is chosen for the first time, starts it
  and keeps settings for each one ([how to use it](../user/USAGE.md#the-launcher-windows)). Tried with PaRappa: built from its disc,
  played, and built again with the code that the first run found. It reads the DualSense, which was not tried with a real one.
  Homebrew works, too (`EBOOT.PBP`, 2026-12-29): two games were built from a folder like that of a memory stick and reached their
  menus. Keys and gamepad buttons can be changed in the window; that was tried with the keyboard, not with a real gamepad.
- **A graphics page in the launcher**: every feature has its own switch for each game, and presets set them together (As on a PSP,
  Sharp, Enhanced, Maximum). Without a choice games look as on a PSP, only sharper. One game's settings can be given to all.
  The features:
  - [x] Picture: better enlarging, smoother edges, more crispness, clearer textures in the distance. They work for all games. The code
    is AnyPSP's own, after the published ideas of AMD's FSR 1 and CAS and of FXAA; it is not those libraries, and not NVIDIA Image
    Scaling. Seen in a race of Ridge Racer 2 at 2 and 4 times the size. Smooth edges, crispness and clear textures together took no
    time that could be measured there (GeForce RTX 4070, 4 times: at most 24 ms for a picture with and without them); better
    enlarging was only timed with everything else, see below. The new things need the graphics card, the CPU draws without them.
  - Lighting. It needs the depth and the shapes of a scene. Games do not tell where their lights are, and many paint light into
    their textures, so the best ones need work for every game.
    - [x] Darker corners (`shaded_corners`, ambient occlusion in screen space): worked out from the depth and the projection of the
      game when its 3D scene is complete, before speed and lives are drawn over it. Seen at one place of Ridge Racer 2; games that
      draw in another order may show it in wrong places or not at all. With everything at the maximum and 4 times the size a race
      there keeps 60 pictures a second, and the slowest picture took 28 ms instead of 24.
    - [x] Shadows (`shadows`), from the depth of the scene. Some games do tell where a light is: Ridge Racer 2 sets one with a fixed
      direction, like a sun, for a part of what it draws in a race. That light is used for the whole scene, and for up to 120 pictures
      after nothing needed it. Without such a light there are no shadows. Only things in the picture throw one, and how thick they are
      is a guess. Seen at a race start of Ridge Racer 2 only; 20 seconds of driving there with all features at the maximum and 4 times
      the size kept 60 pictures a second, the slowest took 26 ms with and without shadows.
    - [x] Glow (`glow`): bright places light up what is next to them. Seen at a race start of Ridge Racer 2 only. It took the graphics
      card 0.04 ms of the 16.7 ms per picture at twice the size.
    - [ ] Reflections. Games do not tell which surfaces are shiny. The only sign is that some are drawn with a picture of their
      surroundings. Counted in Ridge Racer 2 (2026-12-29): the cars in its menus are, but at a race start such surfaces cover
      next to nothing, and the road is drawn like everything else. So this needs a list of shiny textures for each game, which could be a part of a
      texture pack. Not begun; games that do not run yet come first.
    - [ ] Ray tracing and path tracing.
  - Motion and screen: screens wider than 16:9, which the PSP already has, and 60 pictures a second for games made for 30. Mostly work for every single game.
  - [x] Textures: packs that replace them ([how](../user/USAGE.md#texture-packs)). Packs come from their makers, never with AnyPSP.
    Tried at a race start of Ridge Racer 2 with a test pattern for 144 textures of twice the size. Not tried with a real pack, and not
    with the packs of emulators, which name their files differently. A picture is read when a game first uses it, so large packs may
    make a game stop for a moment.
  - DLSS, frame generation and ray tracing: see "NVIDIA, AMD and ray tracing" below.
- **Playing over the internet.**

## What is left, and what would be nice (researched 2026-12-29)

Compared with the feature lists of [PPSSPP](https://github.com/hrydgard/ppsspp), [Zelda 64: Recompiled](https://github.com/Zelda64Recomp/Zelda64Recomp),
[N64: Recompiled](https://github.com/N64Recomp/N64Recomp) and [RT64](https://github.com/rt64/rt64), and with what AnyPSP has. Ideas only,
no code was looked at. The order inside a block is the order to do them. Things that make games work come before things that make them nicer.

**1. Games work from start to end** (most important)
- [ ] Play further than the first scenes: all 19 games that run, starting with Ridge Racer 2 and PaRappa (step 2 of "What is next").
- [x] A list of games with what works, kept for everyone to read: [GAMES.md](../user/GAMES.md).
- [ ] The functions that games need and that are still missing: tasks 27, 29, 30 and 31, and the tests that still differ from a PSP.
- [x] Functions that only returned a fixed answer, first round (2026-12-30), from the public documentation of uOFW:
  - Rapid fire of buttons (`sceCtrlSetRapidFire`, `sceCtrlClearRapidFire`) works.
  - `scePowerSetClockFrequency280`, `300` and `350` set the speed of the processor. They were ignored.
  - `sceKernelTotalMemSize` gives the size of the user memory, usually 24 MB. It said 32 MB.
  - Corrected answers: the battery limits are in mAh, the temperature is an error since firmware 1.50, and five `sceKernelStdio`
    functions only return an error on a PSP too.
  - Checked with unit tests only, not with a game.
- [x] The PSP camera and other USB accessories (`sceUsbCam`, `sceUsbAcc`, 2026-12-30), also from uOFW. Every function said "OK",
  as if a camera were attached. Now they give the errors of a PSP without one, so that games can tell. The computer's own camera
  is not used. What `sceUsbCamGetFwUpdateResult` and `sceUsbCamEnterFwUpdateMode` do is not documented. No camera game was tried.
- [x] Functions for drivers and system programs (2026-12-30), also from uOFW:
  - Drivers can register for events of the system and for going to sleep and waking up, and send them (`sceSysEventForKernel`,
    `sceSuspendForKernel`). AnyPSP itself never sleeps, so it sends none.
  - `sceHttpStorage` keeps the passwords and cookies of web pages in two files on `flash1:`. uOFW's text checks the wrong
    file when the second one is opened; that is taken as a slip there.
  - Modules can be found by name or address, and the kernel's `sceKernelGzipGetInfo` works.
  - Checked with unit tests only: no program here uses them.
- [x] Functions that already worked but not under every name (2026-12-30). Firmware versions and libraries give the same function
  different numbers, and about 70 of those still led to a fixed answer. Also new, from uOFW:
  - A program can start another one the way that the PSP's menu does, from a disc or the memory card, and the kernel can call a
    program's exit callback.
  - A file can take over the number of another open file (`sceIoReopen`), also those for text output.
  - The switches that hold parts of the PSP in reset or give them their clock (`sceSysreg_driver`) keep their state. Nothing in
    AnyPSP listens to them, and what a PSP has set at the start is not documented, so they start with all bits off.
  - The menu is told the real size of the memory, 64 MB.
- [x] Helpers of the network libraries (2026-12-30), from [JPCSP](https://github.com/jpcsp/jpcsp):
  - The text functions of `sceNet_lib` (length, copy, compare, print and so on) work. They said 0 for everything.
  - The table of character kinds was wrong for the space, digits, tabs and line breaks.
  - Memory from `sceNetMallocInternal`, the drop rate of the wireless part (kept, but nothing is dropped), the name and key for signing
    in to a network, and the mode register of the calculator (`sceFpu`).
  - `sceHttp` and `sceSsl` say so when they are started twice or were never started.
  - Cookies in `sceHttp`, after the public standard ([RFC 6265](https://www.rfc-editor.org/rfc/rfc6265)). The PSP's own saved list of
    cookies has no documented form, so it is always empty.
  - `sceP3da` (sound around the listener) mixes its sounds since 2027-01-01, so they are heard. The public description leaves out how
    the position changes a sound, so all come from the middle.
- [ ] Need for Speed: Most Wanted 5-1-0 can stop early in a race (seen 2027-01-01, cause unknown). It reads a list of textures at
  0x0881A168 and finds other data there ("Bad guest memory access at 0x7754206E", once 0xB15A1B6F). It happened in 8 of 17 runs within a
  quarter of an hour, also with the code from before that day, and then in none of about 80. The hard disk was full at that time and the
  game was read from a memory card. Tried without bringing it back: the same clock, a busy computer, slow reads, little free space.
- [x] What the test games ask for (2027-01-01). 19 games import 527 different functions. AnyPSP has an answer for each of them; 12 answer
  the same each time, and for most of those a PSP does too (`sceMpegInit`, `sceKernelStdout`). So stubs are no longer what stops these games.
  - The program itself now tells which functions only say "fine": `anypsp-nid-dump` marks them with 2. There are 3889, most of them in the
    libraries of the system menu and in drivers.
  - A function that works under one number or for programs now also works wherever else its name is listed (`finish_by_name`).
    That finished 7 entries. 4 others had been hidden behind a simple answer, such as `sceDisplayGetBrightness`.
  - Other modules can ask the ad hoc library to call them back (`sceNetAdhocctl_lib`). 
  - `sceUsbGps` (13 functions) is a driver that runs and finds no receiver, with the states and errors that
    [PSPSDK](https://github.com/pspdev/pspsdk) describes. Before, it always said "fine" and left the program with old memory.
- [x] MP4 movies (`sceMp4`, 2026-12-31). 27 functions that only said "OK" now work: they read the file through the game's own functions,
  hand out pictures and sound, and decode the AAC sound. The format is public (ISO/IEC 14496-12); the calls follow
  [JPCSP](https://github.com/jpcsp/jpcsp) and the test programs of [pspautotests](https://github.com/hrydgard/pspautotests).
  - `video/mp4/avchold`, 20 short movies recorded on a PSP, gives the same output. The suite's sample movie plays completely, with
    all 300 pictures and all of its sound. No game that uses `sceMp4` was at hand.
  - The same recording shows how long the PSP's video decoder keeps pictures back, and that now holds for all videos: as long as the
    video says itself, and otherwise three pictures. It was always one before. Videos that need more than three reference
    pictures give an error, as on a PSP.
  - Our own choices, because no source shows them: times are counted from the start of the file, also after a jump, and a file that
    cannot be read gives the error "invalid value".
  - Not described anywhere: ten calls for edit lists, metadata and samples without a buffer. They stay as they were.
- [x] What the video decoder says about a picture, and small helpers (2026-12-31):
  - `sceVideocodec` and `sceMpeg` give programs the decoder's own notes: the times and kind of the last unit and of each picture, and
    what the video's headers say about its clock and buffer. This follows `video/mpeg/avcdetail`, recorded on a PSP. That recording still
    counts as failed: it also prints addresses inside the PSP's second processor, which AnyPSP does not have, and four words more of
    `sceMpegAvcDecodeDetail` than the library of real games writes.
  - `sceVideocodecStop` hands out the pictures that still wait. Decoding without data and asking twice for the decoder's memory are errors.
  - The USB microphone (`sceUsbMic`, 7 functions) records silence and takes as long as a real one. After
    [PPSSPP](https://github.com/hrydgard/ppsspp); no recording of a PSP is known.
  - For homebrew: a thread or module by its name (`sctrlGetThreadUIDByName`, `kuKernelFindModuleByName`),
    `sceKernelIsUserModeThread`, and `strtol`.
  - Looked at and left out, because PPSSPP has them empty too or only guesses: `sceGameUpdate`, `mp4msv`, sending
    with `sceSircs`, `sceNetUpnp`.
- What this means for games (counted 2026-12-30): the main programs of 22 disc games ask for 557 different functions. None is missing,
  and 22 still give a fixed answer. For most of those the answer never changes on a PSP either, such as the address of the graphics
  memory. Not real yet are the web browser dialog, the test version of the network dialog and the start of `https`. So more fixed
  answers are not what holds these games back; functions that work but differ in details from a PSP are. Modules that a game loads
  later were not counted.
- [ ] The same for the rest. Those without a public description stay as they are until one turns up.
- [x] The launcher shows which function of the PSP a game needed when it stopped, and every run leaves a report. It also says when a
  game was built with an older AnyPSP and does not know the newest settings. Programs that are started without the launcher only write
  the reason to their console.
- [x] Encrypted games: 25 of the 45 discs looked at. AnyPSP will not get keys. The launcher explains it for each such game, and takes
  a program that the owner has decrypted from beside the disc image. Tried with a made-up disc, not with a real game yet.
- [ ] Encrypted modules (PRX files) on such discs: they are skipped now. Those that hold a game's own code would have to be taken from
  the owner's decrypted copies, too.

**2. Easier to use**
- [x] Front page of the project: says what works today and shows the measured results.
- [x] Launcher: homebrew (`EBOOT.PBP`), keys and gamepad buttons in the window, one setting for all games.
- [x] Launcher: use with a gamepad only (2027-01-01). Adding a folder still needs the mouse or keyboard.
- Copying saves from and to a real PSP will not work: a PSP encrypts them with Sony's keys, and AnyPSP has none.
- [ ] Linux: programs build and run there, but the window, sound, gamepads and the graphics card drawing only exist for Windows. Needs
  the SDL part of task 14 and a Vulkan version of the drawing. That would also be the way to the Steam Deck.

**3. Playing is more comfortable**
- [x] Screenshots with a key (`F12`), speeding up (`F4`) and slowing down (`F3`). The sound keeps up by getting higher or deeper; keeping
  its pitch would need a better method.
- [x] The right stick as four buttons that can be chosen, for games that turn the view with buttons (2026-12-29, not tried with a real
  gamepad). Really analog only with work for a game.
- [ ] Tilting the gamepad. A PSP has no rumble, so no game asks for it.
- [x] Less delay between a button and the picture: measured, see step 3 of "What is next". Little left to win.
- [x] Cheats in the CWCheat format, which players already have files for, with a list in the launcher (2026-12-29). Codes that change the
  program work too: the runtime notices that the code is another one and interprets it. Pointer codes with repeated writes are refused, because
  the public description is not sure what they do.
- [ ] Save states. Hard here: a running game also lives on the stacks of native code, which cannot simply be written to a file. The
  saves of the games themselves work.
- [ ] Achievements (RetroAchievements). Needs the internet and the rules of that service.

**4. Games look and run better than on a PSP**
- [ ] The rest of the graphics page above: reflections, wider screens.
- [ ] 60 pictures a second for games made for 30. RT64 draws pictures in between by matching the objects of two pictures, so the game itself
  keeps its speed. That is more general than changing every game, and gives the motion that other techniques need.
- [ ] Mods: replacing functions of a game with own code, as N64: Recompiled does. This is a strength of a recompiler, and the base for
  changes to single games, which stay outside of the engine.
- [x] Texture packs: pictures are read in the background, also JPEG and DDS with BC1 to BC3 (2027-01-01). Left: BC7, which Windows does not read.

**5. Playing together**
- [x] Ad hoc between programs on one computer (2026-12-29, task 29).
- [x] Ad hoc between computers of one network, with the setting `home_network` (2026-12-29, task 29). Not yet tried with two real computers.
- [x] The internet functions: access points, names and sockets, with the setting `internet` (2026-12-29, task 30).
- [ ] Ad hoc over the internet through a server, then together with PPSSPP (task 29).

**6. The whole PSP system** (a goal of the project owner, after the blocks above)
- [x] The PSP's own menu (XMB) starts, shows its columns and follows the buttons (2026-12-29), from a user's own decrypted firmware
  6.61. AnyPSP starts the modules that `pspbtcnf.bin` names, links the variables that modules share, and does the work of the
  drivers below.
- [x] In the launcher (2026-12-29): a folder with the decrypted firmware shows an entry "PSP menu", which is built and started like a
  game. Tried with the launcher's own functions and a real firmware: about 40 seconds to build. Not tried by clicking.
- [x] One PSP for everything (2027-01-01). The menu and all games share one memory stick and one set of system files in the
  launcher's folder `anypsp_shared`; before, each game had its own. Saves that existed are copied there once, and the originals stay. *Insert disc* in the launcher
  puts a game into the menu's Game column, and it runs there as its built program instead of in the slow interpreter. Tried with
  Spider-Man 3 and a 6.61 firmware: started from the menu, loaded its save, left with HOME, back in the menu. Saves of five games stood
  together in the list of saved data, and the same save loaded when the game was started directly. Not tried: changing the disc while the menu runs, which AnyPSP
  cannot do, and a game with more than one disc
- [x] *Add PSP firmware* in the launcher (2026-12-29): it checks the chosen folder and says in plain words what is missing, still
  encrypted or unreadable ([guide](../user/USAGE.md#adding-your-firmware)). Clicked through in the window with a real decrypted firmware, a
  made-up encrypted one, and a folder without any.
- [x] The PSP's Initial Setup on the first start (2026-12-29): language, time zone, clock and nickname. When the program is closed in
  the middle of it, the next start skips it. Nobody has checked whether a PSP does the same.
- [x] The menu's modules are recompiled as well (2026-12-29), after "Build again" for those that the first run has seen. 1,500 pictures
  of the menu took 11 seconds before and take 6 now (drawn by the CPU). For this, the menu's random shift of its modules in memory is
  always the same amount in AnyPSP.
- [x] Photos, music and videos from the memory stick, the list of saved data, the search for Game Sharing, and the PSP's own keyboard
  in the internet search (2026-12-29). Tried with one MP3 file and one MP4 file (H.264 with AAC). Files with copy protection cannot be played.
- [x] Settings and games (2026-12-29): the theme's color, which is still there after a restart; a disc in the Game column with its picture
  and moving icon; starting PaRappa the Rapper from it, leaving with HOME, and coming back. The question that HOME asks looks like
  the PSP's messages since 2027-01-01, see "All system dialogs" below.
- [ ] The functions the menu asks for that have no behavior yet. A recording of a real PSP names 1,989, and 663 had none when it was
  read. The menu goes on without those that it was seen calling: `sceUsb` 8BFC3DE8 and 89DE0DC5, `sceMePower_driver` 1862B784 and E9F69ACF,
  `sceImpose_driver` CE16DF6D, `sceDve_driver` ED631526 and 253B69B6, `sceNetAdhocDownload` C8402ACD (InitClientWithMpid), `SysMemForKernel` 807179E7 (SetParamSfo), and
  `sceUtility_netparam_internal` 6B1BC62C. Those of `sceMSAudio_driver` and `sceMgr_driver` are copy protection and stay missing.
- [x] The wave in the background (2026-12-29). It is a curved surface, and AnyPSP left out the wrong side of all such surfaces when a
  program asks for one side only. This can also have hidden things in games.
- [x] The Settings column (2026-12-29): every entry except System Update was opened and shows its values, also the battery and system
  information. USB Connection waits for a cable, which AnyPSP does not have. Formatting the memory stick is refused on purpose, because it is a
  normal folder with the user's files.
- [x] The internet browser (2026-12-29): the firmware's own, with its keyboard, cursor, links and JavaScript. It opened a page from the
  memory stick (`file:/a.html`), and over the menu's own connection dialog the first website, http://info.cern.ch, and followed a link there.
  Not tried: Flash, downloads, bookmarks.
- [x] `https` (2026-12-29, on Windows): `sceHttp` leaves the encryption and the check of the certificates to the computer, because the PSP's
  own list has expired and today's servers do not speak its versions any more. The browser opened https://lua.org. Sites with an expired,
  self-signed, wrong or untrusted certificate were refused. A PSP lets the user go on anyway after a warning; that is missing, and so is Linux.
- [x] Changing the settings (2026-12-29): values of the video, photo, system, theme, date, power, display, sound and RSS pages were changed.
  They show at once and are in the registry; language and UMD settings were also seen after a restart. Not changed: nickname,
  password, network connections, "Restore Default Settings". AVLS and the normalizer do not change AnyPSP's sound, and it never sleeps.
- [x] Games follow the menu (2026-12-29): language, nickname, date and time format, time zone and the button that confirms come from what was chosen
  there, also for games that the launcher starts. Ridge Racer 2 came up in French. The level of parental control is not passed on, because
  it is not known how a PSP turns it into the number that games get.
- [x] Clock and time zone (2026-12-30): setting them in the menu works and lasts. AnyPSP only remembers the difference to the computer's
  clock, which is never changed. Games that the launcher starts follow both. "Set via Internet" was not carried out.
- [x] UMD video (2026-12-30), as far as it can be tested without a film: a disc's kind now comes from its folders (`PSP_GAME`, `UMD_VIDEO`,
  `UMD_AUDIO`) instead of always being a game. A made-up disc shows up under Video with its title and picture, and the menu's own player opens
  and asks for `PLAYLIST.UMD`. Playing a film is untested; that needs an image of a real UMD video. Music discs are untested as well.
- [x] Missing functions of the menu (2026-12-30): the USB port's callback and the two for the speed of the sound processor. Those that are left
  have no public description (`sceDve_driver`, `sceImpose_driver`, `sceUsbstor_internal` and some others, known by number only) or belong to copy
  protection (`sceMgr_driver`, `sceMSAudio_driver`). They stay marked as missing.
- [x] Playlists (2026-12-29): `.m3u8` files in `PSP/PLAYLIST/MUSIC` play in their own order. The menu only counts songs that are in the
  folder `MUSIC` of the memory stick, not those in `PSP/MUSIC`.
- [ ] Playing a UMD video, and music discs: needs an image of a real one.
- Limits: homebrew is listed in the Game column but does not start there, because the menu checks Sony's signature. It starts from
  AnyPSP's launcher. The menu itself is Sony's program. It is never part of AnyPSP; users bring the firmware of their own PSP, in a form that
  they have decrypted. Functions without public documentation are written from what a real PSP can be seen doing, or stay marked as
  missing. Services of Sony that are switched off, such as the store, cannot come back.

**7. Later or maybe**
- Videos of the game, other languages, macOS and Android.

**8. Last: a download** (decided by the project owner: when the rest is done)
- [ ] A short video that shows the project, at the same time: games, the launcher, pictures before and after.
- [ ] **A download.** A first beta is on GitHub since 2027-01-01. The full release comes when the rest is done.
- [x] **No Visual Studio needed.** The download (79 MB) has parts of llvm-mingw and AnyPSP's finished libraries. Games run as fast as with Visual Studio, and build faster: LocoRoco in 18 seconds. `tools/pack_release.py` puts it together, and a tag `v*` publishes it (`.github/workflows/release.yml`).

### NVIDIA, AMD and ray tracing

| Technology | Can AnyPSP have it? |
|------------|---------------------|
| NVIDIA Image Scaling | Yes: MIT license, any graphics card. AnyPSP has its own code for the same purpose, so only if it looks better |
| AMD FSR 1 | AnyPSP has its own code after the same published idea |
| AMD FSR 2 and newer | Needs the motion of the picture. The current kit is for Direct3D 12 and Vulkan; its license has to be read in full first |
| NVIDIA DLSS, frame generation | **Not in AnyPSP itself.** The [license](https://github.com/NVIDIA/DLSS/blob/main/LICENSE.txt) (4e) forbids uses that would put it under an open source license, and AnyPSP is GPL v2. It also needs motion |
| NVIDIA Reflex | Not checked. The aim, less delay, is in block 3 |
| Ray tracing on the card's own units | Yes, but only with Direct3D 12 or Vulkan; AnyPSP draws with Direct3D 11. A Vulkan version would serve Linux as well |
| Path tracing | After ray tracing. Even RT64 lists it as planned. Many games paint light into textures, so it needs work for each game |

So the motion of objects and a Vulkan version are the two steps that open most of the rest.

## Tasks (plan of 2026-12-28)

**Goal:** a commercial-style program boots, draws, plays sound and saves. NID counts
cannot show this, so the main measure from here is
[pspautotests](https://github.com/hrydgard/pspautotests): small PSP programs with output
recorded on real hardware.

**Results** (pspautotests `59f23c0`, compared line by line; pass counts at the first baseline
`a3712cf`, after the scheduler rewrite of task 5, and now, after tasks 13 and 19, measured with MSVC on Windows):

| Group | Tests | First baseline | After task 5 | Now | Fail | Crash | Other |
|-------|------:|---------------:|-------------:|----:|-----:|------:|------:|
| `cpu` | 56 | 3 | 37 | 43 | 8 | 5 | 0 |
| `threads` | 165 | 10 | 135 | 145 | 20 | 0 | 0 |
| `intr` | 12 | | | 10 | 2 | 0 | 0 |
| `display` | 13 | | | 10 | 3 | 0 | 0 |
| `sysmem`, `ctrl`, `power`, `dmac` | 23 | | | 21 | 2 | 0 | 0 |
| `io`, `rtc`, `string`, `hash`, `ccc`, `misc`, `umd` | 39 | | | 26 | 11 | 2 | 0 |
| `utility` | 28 | | | 24 | 4 | 0 | 0 |
| `gpu` | 116 | | | 112 | 4 | 0 | 0 |
| `audio` | 79 | 2 | | 74 | 5 | 0 | 0 |
| `video` | 38 | | | 26 | 12 | 0 | 0 |
| `jpeg` | 11 | | | 8 | 3 | 0 | 0 |
| `font` | 23 | | | 19 | 4 | 0 | 0 |
| `net` | 126 | | | 100 | 26 | 0 | 0 |
| **Total** | **729** | | | **600** | **122** | **7** | **0** |

Regenerate with (needs a C++ compiler and about 10 minutes with `clang++` on two cores; on Windows leave out `--cxx` to use
Visual Studio, and pass `--build build-msvc`):

```
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build --parallel
python3 tools/run_pspautotests.py --cxx clang++ cpu/ threads/ sysmem/ intr/ io/ rtc/ ctrl/ display/ \
    string/ dmac/ hash/ ccc/ misc/ power/ umd/ \
    utility/dialog/ utility/msgdialog/ utility/savedata/ utility/systemparam/ gpu/ audio/ video/ jpeg/ font/ net/ --timeout 150
```

Compiled tests are kept, so later runs mostly only link and run. Some `display` and `threads` tests measure
microseconds and can fail when the computer is busy. It was during tasks 8 to 11: `ctrl/vblank`, `intr/vblank`,
`display/isstate`, `display/multiphase`, `display/waitcontext`, `threads/callbacks/recursion` and `threads/msgpipe/receive`
passed in some runs and failed in others, and are counted as passes. Each test leaves its `diff.txt` in `build/pspautotests-run/<test>/`. The totals leave out
`me`, whose features are a later task; `modules` is described in task 8. Many failures are timing or error-code
details; the tasks below are ordered by what stops programs from running, not by number of tests.

### Milestone A - Correct CPU (do first)
1. [x] **Test runner.** `tools/run_pspautotests.py` downloads the pinned suite (it is not copied into this
   repository: its license file is a placeholder), recompiles, builds, runs and compares each test, and
   prints a summary per group. `--json` and `--baseline` report tests that stopped passing.
2. [x] **VFPU instructions.** `core/runtime/vfpu.cpp` replaces the old vector code, which decoded 35 of 111
   instruction families and read registers from the wrong rows. All families that `psp-as` can assemble now
   decode and run, including `bvt`/`bvf`, the control registers and the prefix rules. `matrix`, `convert`,
   `minmax`, `gum`, `vregs` and `vrnd` match hardware. Known differences:
   - `vrcp`, `vrsq`, `vsqrt`, `vexp2`, `vlog2`, `vasin` and small `vsin` values can differ in the last bits that
     the hardware keeps (it interpolates tables). This is all that is left of `vector`.
   - Not modelled: the delay before `bvt` sees an `mtvc`, and the stale value that unpack instructions return for
     an out-of-range swizzle.
3. [x] **Integer and FPU errors.** Division by zero, `rotr`/`seb`/`wsbh` encodings, all 16 compares, rounding modes, `FS`,
   NaN results, `ll`/`sc`, unaligned jump targets, `$ra` of branch-and-link. `fcr31` flags are kept up to date in functions
   that read `fcr31`; doing it everywhere would slow down all float code. A branch in the delay slot
   of another branch does what a PSP does in all 400 combinations (2027-01-02). Not
   modelled: the data cache, `eret`, and jumps into the middle of a function whose label the program takes the address of
   (`cpu_branch`, `jump/unaligned`, `branch_link_ra`): only these tests do that.
4. [x] **Native VFPU code.** (done 2026-12-29) `core/runtime/vfpu_fast.hpp` decodes the common vector instructions while the
   program is compiled and does the arithmetic with SSE, or plain C++ on other processors: loads and stores, moves, `vadd`,
   `vsub`, `vmul`, `vdot`, `vscl`, `vhdp`, `vcrsp`, `vmmul`, `vtfm`, `vhtfm`, `vmscl`, `vmmov` and a few more. With a prefix
   pending, and for all others, the exact executor runs. 1,008 instructions gave the same bits as before on 4 million random
   register sets, special values included. Not done: prefixes that are known when compiling.

### Milestone B - Kernel behaviour games depend on
5. [x] **Thread scheduling and waits.** `sce_kernel.cpp` completes waits itself, in the order of each object's queue, before
   another thread can take the object. Callbacks interrupt `*CB` waits, short timeouts follow the measured timer limits,
   vblank waits share one interrupt, and recompiled loops call `anypsp::poll()`, so a thread that spins without calling the
   kernel is still preempted by timers, vblanks and better threads. What still differs in `threads`:
   - Tests that measure how long kernel calls take (`costs`, `callcosts` (stops with an error), `alarmcosts`, `handoff`, `preemptsyscall`,
     `scheduling`, `vblankwake`, `combos`; `handoff` changes from build to build): calls cost no emulated time here.
   - `threads/create` expects stacks above 0x0A000000 (recorded on a console with more memory); `profiler`
     and `scheduling/dispatch` are open.
   - Small differences not looked into yet: `alarm/set`, `events/wait`, `semaphores/wait`, `mbx/receive`, `msgpipe/data`,
     `scheduling/delaylen`, `scheduling/preemptuser`,
     `scheduling/syscallkinds` (stops with an error), `threads/kernel/priority`,
     `tls/delete`, `vpl/allocate`, `vpl/memory`. `mbx/receive` passed for a while and now reports 3 ms left instead of 4.
6. [x] **Argument checks and error codes.** `ThreadManForUser`, `intr`, `display`, `sysmem` (with kernel heaps that grow and the
   partitions a kernel program may use), `ctrl` (samples per vblank or cycle, waits for the next one), `power` (clock steps, the
   volatile memory lock) and `dmac` follow the recorded results. Calls that wait refuse to do so in handlers and with
   interrupts or dispatching disabled. What still differs:
   - `intr/waits`: `sceAudioSRCOutputBlocking`. `intr/delays`: the same checks in `sceSasCore`, `sceAtrac3plus`
     and `sceMpeg` (tasks 12, 13).
   - `sysmem/partition` and `sysmem/sysmem` depend on what else was loaded on the recording console (free gaps, the length of
     the program's path). `vblanklen`, `vblankphase` and `hcountwrap` measure microseconds; so does `hcount`,
     which passed before and failed on a busy computer during task 8 (to be repeated on an idle one).
7. [x] **TLS, timers, memory.** `sceKernelGetTlsAddr`, thread-local pools and VTimer handlers work; pools use the kernel's
   own allocation order; `sysmem.cpp` manages the real 24 MB user partition (programs load at `0x08804000`).

### Milestone C - Loading a whole program
8. [x] **Modules at run time.** `module_manager.cpp` loads a program's own decrypted PRX files: it relocates them to the
   memory they get, links their imports to AnyPSP's libraries or to other modules, runs `module_start` and `module_stop` on
   threads of their own, and unloads them. 12 of the 13 `modules` tests pass. Encrypted modules (the firmware's) only get an
   id, because AnyPSP provides their libraries itself. What is still open:
   - Module code runs in the interpreter until it is recompiled with `anypsp-recomp --modules` (task 16).
   - Imported variables are not linked.
   - `modules/unresolved` calls a function that no library has. The PSP returns an error there; AnyPSP stops and reports it,
     since it cannot tell such a function from one that it still lacks.
9. [x] **Disc and file access.** `disc_image.cpp` reads ISO and CSO images of the user's own disc (`--disc <file>`, or
   `disc0.iso`/`disc0.cso` in the root folder), by file, by sector and as raw `umd0:`/`umd1:` device. Asynchronous calls run in the
   background with priorities and callbacks, `sceIoIoctl`/`sceIoDevctl` answer for the disc and the memory stick, programs
   start in their own folder, and `sceUmd` has a drive state that programs can wait for. All 6 `umd` and 12 of 15 `io` tests pass.
   No commercial disc has been tried. What is still open:
   - `io/iodrv` adds a device driver of its own (`sceIoAddDrv`), which is not supported. `io/directory` and `io/io` differ in
     how files had been copied to the recording console.
   - `sceIoAssign` has no effect, and file calls take the time of a fast memory stick, not of a disc.
   - The `umd` tests run with a small generated image. Disc commands that no test uses follow public homebrew documentation.
10. [x] **Save data and dialogs.** `savedata.cpp` handles all 23 modes of `sceUtilitySavedata*` with files in
    `ms0/PSP/SAVEDATA` and `PARAM.SFO`. Message dialogs return the button, the on-screen keyboard is described below, and all dialogs share one state as on the PSP. They are drawn over the picture in the window; without
    one they confirm themselves (see USAGE.md). 24 of the 28 `utility` tests pass. What is still open:
    - Protected files are not encrypted, because that needs Sony's keys. Saves cannot be exchanged with a real PSP.
    - [ ] **All system dialogs the same as on a PSP** (wished for on 2027-01-01). Saving, loading, deleting and messages are done,
      the network and the others are not. Done like the keyboard: AnyPSP's own code draws them with the pictures, places, font and words of the
      user's firmware copy (`savedata_utility.rco`, 12 languages). Nothing of them comes with AnyPSP; without the files its own
      dialogs stay, in English and with ASCII letters only. What the files do not say was measured in the saved data screen of
      the PSP menu, which runs here: where everything is, how the list glides, the light around the chosen save and behind the
      chosen answer (it comes and goes every 72 pictures), shadows, and damaged saves. As on a PSP, "No" is the first choice
      before something is overwritten or deleted, "No" leads back to the list, and the list ends at its ends. Tried in
      Spider-Man 3. Guessed or not done: how long "Saving..." stays (one second here; on a PSP as long as the memory stick
      needs), whether a new save has a shadow, sounds, moving icons and the background picture of a save, and how the game's
      picture behind it is darkened (that follows PPSSPP). No picture of a real PSP's save menu in a game was compared
    - **On-screen keyboard** (2026-12-29). Keys, buttons and steps follow Sony's instruction manuals (PSP-1000 to PSP go, English
      and Japanese); places, sizes and colours were measured in pictures of a real one. It has the telephone layout, numbers
      only, web addresses and the full-size layout of system software 5.00, offers the input modes that the program asks for, and shows its
      words in English, French or Japanese. Not known from any source found, so left out: the symbols beyond those printed on
      `.@1` and `/=0`, accented letters, most web shortcuts, two keys of the full-size layout, the words in other languages, and
      Japanese, Korean and Russian input. How the selected key, unconfirmed letters and the help page look is a guess.
    - **The original look of the keyboard** (2026-12-29). When the user's copy of their PSP's files has
      `flash0:/vsh/resource/osk_plugin.rco` and `flash0:/font/ltn0.pgf` (`jpn0.pgf` and `kr0.pgf` for more characters), the
      keyboard is drawn with Sony's own pictures, places, help page, font and words, in all languages of that file. AnyPSP contains
      none of it; without the files it draws the keyboard described above. `core/media/resource_file.cpp` reads the format:
      an index, pictures (GIM) and texts, each packed with an adaptive range coder. The tests use made-up data only.
      The file does not say, so these follow pictures of a real one or are guesses: where the shadow of a key is and
      how strongly shadows of neighbours add up, how the box of a key's characters is filled, and how the cursor looks. Still
      unknown: which characters each key has beyond the printed ones, the pages with accents and symbols, and the last three
      keys of the full-size layout. Those are decided in `osk_plugin.prx`, which is encrypted and is not read here.
    - `msgdialog/dialog` and `msgdialog/workshare` measure how much CPU time the dialog takes, `savedata/nomemstick` needs a
      console without a memory stick, and `systemparam` expects the settings of the recording console.
    - The game sharing and sign-in dialogs end as cancelled, and the browser reports too little memory. Those for the network,
      pictures and installed data do their work since 2027-01-02.

Only decrypted programs are supported. Decryption keys and game files stay out of the project.

### Milestone D - Picture, sound, video
11. [x] **GE gaps.** Bezier and spline patches, bounding-box jumps, mipmaps, dithering, clipping, fog and lighting now follow
    recordings of a PSP, as do the mirrors of video memory. `sceGe` has a real queue: 64 lists that run in the background,
    stall, pause, break and continue, save and restore contexts, and deliver signals and finish callbacks as interrupts. 102 of
    the 116 `gpu` tests pass (73 before), and `speed`, `splinesurface` and `zbufferfog` show their scenes. 27 other
    samples were run again and still draw. `ANYPSP_SAVE_FRAME` saves a picture (see USAGE.md). What is still open:
    - `gpu/exact` (9 tests) compares checksums of whole pictures, and `commands/light` differs by one rounding step.
    - The 4 MB video memory mode (`ge/kernel/edram*`, 3 tests), and `simple/simple`, `texmtx/negq` and `texmtx/prims`.
    - Signals that set texture and palette addresses follow public documentation; no recording covers them.
    - The SDK demo `font` was not at hand as a compiled program, so it is not known whether it still shows an empty scene.
    - The SDK sample `signals` needs a stall address that its signal handler sets, which later firmware drops for programs of
      SDK 1.x. AnyPSP keeps it only for programs that declare no SDK version; no recording covers those.
    - Lists take only as long as this computer needs to draw them, not as long as a PSP would.
12. [x] **Sound.** Decoder choice: `third_party/at3_standalone`, the ATRAC3/ATRAC3plus decoder that PPSSPP cut out of FFmpeg
    (LGPL 2.1 or later), and the bundled `minimp3`; so sound needs no FFmpeg. 74 of the 79 `audio` tests pass (2 before).
    - `sceAtrac3plus` decodes whole files and streams, with loops, second buffers and the low-level calls. `sceMp3` follows the
      PSP's buffer handling, seeking and error codes. `sceAudiocodec` decodes single ATRAC3, ATRAC3plus, MP3 and
      (since task 13) AAC frames.
    - `sceSasCore` plays ATRAC3 voices and has the reverb of the PlayStation's sound chip (documented by psx-spx).
    - `sceAudio` mixes its eight channels and the SRC/Output2/Vaudio channel; before, sounds of different channels were played one
      after the other. Blocking calls return when the PSP's would.

    What is still open:
    - `reverb/upsample` and `reverb/volume` differ in one line each; no recording shows exact reverb levels.
    - `atrac/stream` notices a damaged frame one frame later than a PSP. `blocking/overhead` and one line of `sceaudio/output`
      measure how long calls take.
    - The microphone hears silence, and `sceVaudio` effects are refused. Linux keeps time but plays nothing until task 14.
13. [x] **Video.** Videos play with sound. Decoder choice: only the H.264, AAC and JPEG decoders of FFmpeg 7.1.1 (LGPL 2.1 or
    later), unchanged and without assembly, in `third_party/ffmpeg`. `core/media` holds the decoders' interface and takes the
    PSP's program streams apart. 27 of the 38 `video` and 6 of the 11 `jpeg` tests pass (0 of `video` before).
    - `sceMpeg` follows recordings of the ring buffer, access units, how long pictures wait inside the decoder, and the color conversion.
      `sceMpegbase` stores pictures the way the PSP's decoder does. `scePsmf` reads the header of a video, and
      `scePsmfPlayer` is the complete player that many games use.
    - `sceJpeg` decodes pictures. `sceAac` plays AAC files, but no recording covers it: it follows `sceMp3`.
    - The mirrors of video memory also work for block copies (`mpeg/cscmirror`).

    What is still open:
    - Decoding takes a fixed time instead of the PSP's, which `psmfplayer/playmode` and `configplayer` count. Six other tests only
      differ in whether a call lets other threads run.
    - `mpeg/avcdetail` also prints addresses inside the PSP's second processor. The rest of what it shows is done (see "Stubs").
    - On a PSP one call can complete several pictures of a video with B-frames and without picture timing. Here they come out one a call.
    - Not seen yet with the video of a real game; it was tested with the suite's own videos.
14. [ ] **Graphics card and platforms.** On Windows the graphics card draws. Linux still has no window.
    - [x] A fast software renderer (2026-12-29). Shapes are collected and drawn by several threads, each with its own rows, so the
      picture does not depend on the number of threads; decoded textures are kept while their data stays the same. 300 random
      scenes give the same bytes in video memory as the old renderer. One picture on 8 threads of an i5-14600K, before and after:
      four full screens blended 24.9 and 2.3 ms, 400 sprites with 20 textures 22.7 and 2.6 ms, 20,000 triangles 23.3 and 5.5 ms.
      A PSP game has 16.7 ms for a picture. Measure with `cmake --build build --target anypsp_ge_bench`.
    - [x] Drawing on the graphics card (2026-12-29), with Direct3D 11 on Windows. The card keeps a copy of video memory in the PSP's
      own layout, and one shader follows the rules of the software renderer with the same integers. Pixels go back to memory when
      the program or the display looks at them. Programs with a window use it unless `use_graphics_card = no`; `ANYPSP_DRAW=card`
      or `cpu` chooses for tests.
      - Compared with the CPU (`anypsp_ge_bench compare 60`): 50 of 60 random scenes give the same bytes, in the others 220 bytes
        differ altogether, most likely from rounding in divisions. The 157 `gpu`, `display` and `utility` recordings give the same
        results.
      - One picture on an RTX 4070 and on the CPU of the same computer: four full screens blended 0.7 and 2.7 ms, 400 sprites 1.4 and
        2.4 ms, 20,000 triangles 5.2 and 7.4 ms. The first race of Ridge Racer 2 needs 70 to 80% of one processor core instead of
        360 to 410%, at full speed both ways.
      - It needs rasterizer ordered views, which older cards lack; then the CPU draws. Only tried on one card so far.
      - Shapes whose color and depth memory overlap are still drawn by the CPU, and textures are still decoded there.
    - [ ] One SDL backend for window, sound and gamepads, so Linux gets all three. Sound plugs in at `host_audio.hpp`.
    - [x] Sharper pictures: several copies of video memory on the card, each for one of the places inside a PSP pixel. The card
      shows the picture in the window itself. Setting `sharpness`. Ridge Racer 2 in full screen (3840x2160, GeForce RTX 4070): full
      speed at 4 times in each direction, 84% at 6, far too slow at 8, so the automatic setting stops at 4.
    - [x] No needless waiting for the card: only what was really drawn comes back to the CPU (games keep palettes right next to a
      picture), and textures of something that was just drawn are made on the card. The same race needs 23% of a processor core
      instead of 86%. `anypsp_ge_bench reflections N` compares such textures with the CPU: no differences in 20 scenes.
    - [x] No damaged colors after a while: drawing now also stops at the end of the drawing region (command 0x16), not only
      at the scissor. Ridge Racer 2 keeps its palettes right of the visible picture and was painting over them. The same
      race driven for 100 seconds: 1,152 damaged palette colors before, none now. A whole race is still to be checked.
    - [x] Smooth videos: when a program copies a picture inside of video memory, the graphics card is asked for all of it once and
      not for every few rows. In the opening video of Ridge Racer 2, a fifth of the pictures came too late (823 of 3,970), now none
      of 2,098. A race of ten minutes up to its result screen
      ran at 60 pictures per second: one picture took 45 ms, no other more than 21 ms, and nothing was missing in the pictures looked
      at. The course was driven by a test program that lost on time. Not seen yet: winning a race, and the replay.
    - [x] Code that a game keeps among its data is recompiled, too, when `--keep-modules` has saved it (PaRappa: 5 places were
      interpreted in every run, now none).
    - [x] A jump in the delay slot of another jump does what a PSP does (2027-01-02, after `cpu/delayslot/branch`). No game is known
      to need it.
    - [ ] PaRappa stops in its first lesson: the music's frame 938 cannot be decoded, and the game waits for it forever. The file in
      memory equals the disc image, in which a few frames have single wrong bits, so that image seems to be damaged. A second
      copy (2027-01-02) differs from it in 29 places and stops at the same beat: FFmpeg, too, finds 2 frames of that lesson's music
      that cannot be decoded in the second copy, and 4 in the first. The PSP also reports an error for a damaged frame, so AnyPSP does not skip it.
    - [x] No flickering dots: Ridge Racer 2 changes its dither pattern for every picture. The card keeps the full colors next to
      the 16-bit ones and shows those (setting `smooth_colors`). Between pictures of the paused race about 250 of 32640 compared
      points still change (CPU drawing: up to 12500).
    - [x] Textures that use an earlier picture keep its sharpness (2027-01-01). Many games draw a scene aside and then paint it on the
      screen. Midnight Club 3 and LEGO Indiana Jones showed it with the PSP's pixels at any setting; now they are as sharp as the others.
      4 times as sharp costs about 4% more time there (GeForce RTX 4070).
    - [ ] Block copies (`sceGuCopyImage`) still copy the PSP's pixels only. No game tried so far shows its picture that way.
    - [ ] `anypsp_ge_bench compare 60`: scene 56 differs from the CPU by a few hundred bytes, and by others each time. Also in 40a1707.
      Since drawing rounds like a PSP (6e06d69), single bytes differ in 23 of these 60 scenes, and in 3 of 40 of `reflections`. Each
      scene has 2 million bytes. The `gpu` recordings of a PSP come out the same both ways.
    - [ ] Choose the sharpness by the speed of the card; 8 times at full speed.

### Milestone E - From test programs to whole games
Found on 2026-12-28 by comparing AnyPSP with what other PSP recompilers needed for their first commercial game
([Yakumo](https://github.com/TeamGDB/Yakumo), [PSPRecomp](https://github.com/jessicanataliagta/PSPRecomp),
[psprism](https://github.com/anthonyhfm/psprism), [PSPLLR](https://github.com/mstan/pspllr),
[psprecomp](https://github.com/sp00nznet/psprecomp)) and by reading our own code. The first three stop **every** large game, whatever
the tests above say; all three have been dealt with.

15. [x] **Programs of the size of a game.** (done 2026-12-28)
    - The functions go into files of about 1 MB (`recomp_funcs_2.cpp`, ...) that compile in parallel, the data into arrays of
      64-bit words. A generated program of 428,000 instructions: 0.5 s to recompile, 15 s to compile with `/O2`, 9.3 MB executable.
    - `setjmp`/`longjmp` work: recompiled functions are native ones, so `longjmp` throws an exception that ends in the function
      that called `setjmp`. Lua and other libraries need it.
16. [x] **Code that changes while the program runs.** (done 2026-12-29) Many games load parts of their code (overlays) over older ones.
    - [x] Notice it (2026-12-28): `DispatchTable::check_code` compares checksums after `sceKernelIcacheInvalidate*`. Changed code runs
      in the interpreter until the old code is back.
    - [x] Recompile a game's own PRX modules (2026-12-29): `--keep-modules` saves the ones a program loads and
      `anypsp-recomp --modules` makes native code of them, used when file and address match. All module recordings give the same
      output with it, and none of their module code is interpreted any more. Not tried with a real game yet.
    - [x] The same for overlays (2026-12-29): `--keep-modules` also saves other code that was interpreted, as `.code` files. Several
      functions can be known for one address; `check_code` picks the one whose code is in memory. The integration test covers it.
      Code only counts as changed after `sceKernelIcacheInvalidate*`, as on the PSP.
17. [x] **Start from the user's own disc or EBOOT.PBP.** (done 2026-12-28) `anypsp-recomp` takes the program out of an ISO or CSO image
    (`EBOOT.BIN` or `BOOT.BIN`, whichever is a plain ELF) or a PBP file. A program from a disc uses the image as `disc0:` and starts
    in `PSP_GAME/USRDIR`; the window shows the title of `PARAM.SFO`. Encrypted files get a clear message: decryption keys stay out
    of the project, so the user has to supply a decrypted file. Not tried with a commercial disc yet.
18. [x] **Finding all functions of a stripped program.** (done 2026-12-28) Functions are also found through pointers in data, addresses that the
    code puts together, jumps past other functions, and gaps between functions. Jumps into the middle of a function work, and
    loops over several functions no longer fill the native stack. `--report run.json` lists what a run interpreted, and
    `anypsp-recomp --entries run.json` recompiles it. Calls of interpreted code in the first 5 seconds:

    | Program | Before | After |
    |---------|-------:|------:|
    | DDLC-LOVE | 38,768 | 97 |
    | Geometry Dash | 28,602 | 2 |
    | Plants vs. Zombies | 6,172 | 0 |
    | iDaft | 3,564 | 1 |
    | Bloxorz | 51 | 0 |
    | Shottrik | 35 | 0 |
19. [x] **Fonts.** `sceLibFont` draws text (2026-12-29). `core/font` reads the PSP's own format (`.pgf`), which games bring along or
    the user has from their own PSP (`flash0:/font/`). Without those files, the PSP's 18 fonts are drawn from fonts that are installed
    on the computer (Latin, Japanese, Korean; `ANYPSP_FONT` names a file to prefer), with the sizes and the choice of font recorded from
    a PSP. Nothing is included in the project. 19 of 23 `font` tests pass; `fonttest`, `glyphs` and `open` need Sony's own files.
    Still open: the widths of single letters differ from Sony's fonts, so text laid out for them can be a little longer or
    shorter, and revision 3 of the format was only tested with made-up data.
20. [x] **Playing comfortably.** (done 2026-12-29, Windows) Gamepads through XInput with the analog stick, a settings file for all keys and
    buttons (`anypsp.ini`), full screen, window size, volume, and a pause, also when another window is active, during which the
    guest's clock stops. The picture keeps its shape. Closing the window now ends the program. Vblanks come at the PSP's
    59.94 Hz of real time, which already limits the frames. Tried with Shottrik by sending keys to its window; no gamepad was
    connected, so that part is only covered by the unit tests of the mapping. Linux gets a window with task 14.
21. [x] **Speed of recompiled code.** (done 2026-12-29) `ANYPSP_SKIP_WAITS=1` lets the guest clock jump ahead where a program
    would sleep, so the run time is the computing time. `tests/bench/cpu_bench.py` writes five small programs with a checksum:

    | Whole run in seconds, about 0.09 of them the start | Before | After |
    |----------------------------------------------------|--------|-------|
    | Integers | 0.11 | 0.11 |
    | Memory | 0.21 | 0.09 |
    | Calls | 0.21 | 0.11 |
    | Floats | 0.20 | 0.10 |
    | Vectors | 0.50 | 0.16 |

    Main memory is accessed without a call, vector code is native (task 4), textures are compared less often, and shapes of
    several display lists are drawn together once somebody looks at video memory. Seven homebrew programs need 0.5 to 4.3 ms of
    the 16.7 ms per picture on an i5-14600K (1.0 to 5.9 ms before); no commercial game was measured yet. Guest registers stay in
    `CpuContext`: integer code is fast enough. The interpreter, which runs modules loaded at run time, is far slower (task 16).
22. [x] **Starting another program.** (done 2026-12-29) `sceKernelLoadExec` ends the program and starts the named file with its
    arguments in a new process, so nothing is left of the first one. If a recompiled version of the file is in the folder
    `programs` next to the first program, it runs; otherwise the interpreter does, which is slow. A program can start itself again
    or return to the first one. `modules/loadexec` passes and the integration test covers both ways. Not tried with a real
    collection; the window is closed and opened again in between.
23. [x] **Time as on the PSP.** (done 2026-12-29) File calls already took time (50 us and 10 MB/s; a real disc is slower). Now creating,
    starting, ending and deleting a thread and switching between threads take what recordings of a PSP show, and better threads run
    while one is created. Threads of equal priority therefore take turns in the PSP's order (`threads/scheduling`). Creating a thread
    resumes dispatching, and a thread that waits for a semaphore stays behind those before it. Left for when a game needs it: a
    choice of the real disc's speed, and the time that single system calls take.
24. [ ] **Test programs beyond pspautotests.** Done 2026-12-29: the integration test also recompiles a program of its own that draws,
    and compares points of the picture on Windows and Linux. A CI job on Linux compares recordings (`cpu`, `gpu`, `font`, `jpeg`,
    `video` and small groups) with `tests/fixtures/pspautotests_results.json` and fails when a test no longer passes. Linux passes
    all of them that Windows does. Left: homebrew games with free licenses, run to a fixed frame and compared as pictures. Then commercial games that contributors own: only a table of results goes into the repository,
    never files or code made from them. Homebrew results (2026-12-29, copies that a contributor had on their memory stick, each
    started in a window and played for up to two minutes with sent key presses; nobody has played one from start to end):

    | Program | Seen so far |
    |---------|-------------|
    | Minecraft PSP Edition | Loads a saved world; looking, mining and the menus work. Thin dotted lines between far blocks come from edges that go exactly through pixels; the recordings of a PSP ask for this rule |
    | Buckshot Roulette | Menu, then the first 3D room |
    | Cuphead (Rust remake) | Menus, choice of a save, the whole story book |
    | Plants vs. Zombies (homebrew remake) | First level: planting, shooting, zombies |
    | Geometry Dash (homebrew remake) | First level at 60 frames per second |
    | DDLC-LOVE | Menus and the start of the story. Text is a little too wide for its box |
    | Minecraft: Story Mode demake | Videos (its own PMP player), menu, first episode |
    | Shottrik | Menus and the start of the story |
    | Bloxorz | First stage, the block moves as it should |
    | The noose (ONScripter) | Menu and the start of the story |
    | iDaft | Its only screen; the sounds were not checked |

    Commercial games (2026-12-29, only results; the program comes from the disc's unencrypted `BOOT.BIN`, no keys are used):

    | Game | Seen so far |
    |------|-------------|
    | PaRappa the Rapper (Europe) | Logos, title screen, first stage with 3D figures, a video, lyrics, music and voices. Recompiles in under a second, builds in 45 seconds. Not checked yet: the other videos, scoring, saving |
    | Ridge Racer 2 (Europe) | Logos, mini-game, menus, a video with subtitles, driver profile, saving and loading, over a minute of the first race at full speed. Recompiles in 2 seconds, builds in 134 seconds. Not checked yet: sound, the end of a race |

    | Avatar: The Last Airbender | Loads files, sound and saves, then stops before its first picture: 36 bytes in the middle of a table of functions in its `BOOT.BIN` make no sense, so that file is probably damaged. A PSP would not notice, because it runs the encrypted `EBOOT.BIN` |
    | Family Guy | Opening videos, title |
    | Initial D Street Stage (fan translation) | Save notice, logos, opening scene, title |
    | LEGO Batman | Logos, title, opening scene |
    | LEGO Indiana Jones | Title, opening scene |
    | LEGO Star Wars II | Choice of language, title, main menu |
    | LocoRoco (Europe) | Title, new game, first talk in the game |
    | Lucky Star (fan translation) | Video with subtitles, title |
    | Midnight Club 3 | Logo, opening video, title |
    | Need for Speed: Most Wanted 5-1-0 | Autosave question, video, title, entering a name |
    | Neon Genesis Evangelion: Girlfriend of Steel | Title, main menu |
    | Neon Genesis Evangelion 2 (fan translation) | Logos, title, main menu |
    | Silent Hill Origins | Logos, title, main menu |
    | Spider-Man 3 (Europe) | Logos, loading, start screen |
    | Test Drive Unlimited | Its start screens and warnings |
    | The Simpsons Game | Logos, title, choice of a profile |
    | Tony Hawk's Underground 2 Remix | Logos, menus, a new story, the first 3D skate park |
    | WRC (Europe) | Choice of language, logos, profile menu |

    Each of these 18 got about half a minute with sent key presses and without sound (2026-12-29).

    Of 45 disc images looked at, 20 have a program that can be read without keys. The others need a copy of `EBOOT.BIN` that
    their owner has decrypted.
    It showed one gap, closed: modules on a disc with a `~SCE` header around the encrypted file were refused, so music, text and
    video never started. Decrypted copies of firmware modules on a disc now also make way for AnyPSP's own libraries.

    It also showed that programs in a window were silent: everything up to the mixed sound worked and was tested, but nobody
    switched the speakers on. The window does it now.

    Ridge Racer 2 showed two more gaps, both closed. The on-screen keyboard answered "nothing entered" when a suggested name was
    accepted as it was, which sent the game back to its title. And races ran at half speed: the drawing code took the depth buffer
    for larger than it is, so it seemed to overlap the picture and one thread had to draw most of it. The race clock ran
    at about half of real time before, and now moves 10.0 seconds in 10.1.

    The other 18 games showed these faults, all closed: functions that run on into the next one; the size of the first stack, which
    programs declare; device names in capitals and with a longer number (`DISC0:`, `umd0000:`); the GP register when it counts from
    the second segment (8 games); `sceMpeg` structures that were larger than games expect, or than their version of the library has;
    layers at the same depth that covered each other only in some pixels (dots all over a picture); programs that switch between
    tasks of their own inside of one thread; modules that change the program when they start; and pictures that a program copies
    into video memory itself, which the window did not show (black videos). Hardly any fault was a missing function: the 10 games with a full list of calls use 230 functions, 221 of them real, and the other 9 only have to report success.

    The homebrew programs showed three gaps, all closed: `MEMSIZE` in `PARAM.SFO` (the 52 MB of a PSP-2000), native stacks that were too small for
    deep calls, and video data that a program copies into the decoder itself.
25. [x] **Help with missing things.** (done 2026-12-29) `--report run.json` writes the functions called, the addresses interpreted, the
    graphics commands that were ignored, and the error when a program stops, in the format of `docs/dev/DIAGNOSTICS.md`.
    `tools/run_report.py run.json` turns it into text. Of the documented graphics commands only two are ignored: smoothing edges
    (0x25) and leaving out patches that face away (0x26).

### Milestone F - Replace the stubs, most needed first
`PROGRESS.md` counts 25,221 NIDs without a real implementation. That number is misleading. Compared with the functions that PPSSPP,
which runs nearly all games, implements itself (names and NIDs only, checked on 2026-12-28):

| Group | NIDs | What to do |
|-------|-----:|------------|
| **1. Games need them**: PPSSPP has a working version, AnyPSP a stub or nothing | 541 | Tasks 13, 19 and 26 to 31 |
| **2. Can stay simple**: PPSSPP also only returns a fixed answer | 135 | Leave; check that the answer is the same |
| **3. Undocumented**: only the NID is known | 16,953 | Leave as they are. Never guess names or behaviour |
| **4. Documented, but games do not call them**: kernel, drivers, menu | 5,211 | VSH track, only when a trace needs them |
| **5. Documented, special**: TV tuner, PSPgo, browser, private parts of network libraries | 2,381 | Leave, unless a program turns up that uses them |

Group 1 by topic, in the order to do them (numbers are NIDs; the same function can have more than one):

26. [x] **Small gaps in libraries that already work.** Done on 2026-12-29: `sceHeap` (real heaps in the program's memory), `sceKernelPrintf`,
    `sceCccIsValid*`, `sceRtcIsAlarmed`, `sceKernelQueryLwMutexLockCount`, times of `sceUtilityLoadAvModule`, shadow glyphs, and
    `sceRtc` corrected against the recordings (Windows file times, error codes, dates out of range). A scan found six working functions that a
    later list of simple answers replaced; `sceImposeGetBatteryIconStatus` was one of them.
    The others keep a fixed answer, because no recording or public documentation says more: `sceUmdGetErrorStat`,
    `sceIoAssign`/`sceIoSync`, `sceUriMerge`/`sceUriSweepPath`, `sceP3da`, `sceUsb*`, `sceKernelTotalMemSize`.
27. [ ] **More media (about 25).** `sceJpeg` and `sceAac` are done with task 13. `sceVideocodec` decodes single H.264 pictures since
    2026-12-30, after the notes in JPCSP. It is tested with a video of our own, not yet with a program that uses it, and its MPEG-4 mode gives
    an error. `sceVideocodecGetFrameCrop`, `ScanHeader` and `SetMemory` are not described publicly; PPSSPP has them empty too.
    `sceMp4` plays MP4 files since 2026-12-31 (see "Stubs" above). Left: ten calls of `sceMp4` (edit lists, metadata), `mp4msv` (2),
    `sceJpegMJpegCscWithColorOption`, `sceJpegDecompressAllImage`, and calls of `sceMpeg` that programs with their own video format use
    (`sceMpegGetAvcEsAu`, `sceMpegAvcCscInfo`, `sceMpegCreateEx`, subtitles). They share the decoders of task 13.
28. [ ] **Custom firmware calls (about 50).** `SystemCtrl*`, `KUBridge`, `ArkCtrl`, `semaphore`: only homebrew and plugins use them.
29. [ ] **Ad hoc multiplayer (about 85).** Works between up to 8 programs on one computer since 2026-12-29: `sceNetAdhoc` (sockets and
    game mode), `sceNetAdhocctl`, `sceNetAdhocMatching`, `sceNetAdhocDiscover`. 74 of the 95 `net/adhoc` recordings, made with one PSP or
    with two, give the same output. Of the other 21, most print how long the radio or the processor takes, `apctl` depends on how
    long the test's own output takes, and `gamemodescan` depends on when a scan starts. The recordings show at most two consoles, so what three or more see of
    each other follows from the rules for two. Ridge Racer 2 is the first commercial game tried (2026-12-29): two copies find each other,
    choose cars, and drive on the same track with the same times and positions. It needed two corrections: new groups are on channel
    11, and `sceNetAdhocMatchingStart` accepts a second stack of size 0. Not seen: the end of such a race, and when the game notices
    that the other player is gone (24 seconds after closing one copy the other still drove on). Since
    2026-12-29 also between the computers of a home network, off until the user allows it (`core/runtime/home_network.cpp`): messages are
    numbered, confirmed and sent again when they get lost. The same 74 recordings match over it, with two addresses of one computer in place
    of two computers. Left: a try with two real computers, more games, then the public ad hoc server protocol, so that AnyPSP can play with PPSSPP.
30. [ ] **Internet (about 110).** Web addresses, tickets and the first HTTP calls answer as on a PSP since 2026-12-29, and so do
    `sceNetInet` (sockets), `sceNetApctl` (finding an access point and connecting) and `sceNetResolver` (names): 20 of the 24 `net/inet`
    recordings give the same output, among them the one of two consoles in one network; most of the others print times. With the setting `internet` these
    calls use the computer's connection; it is off until the user allows it, and then there is one access point, called AnyPSP. Checked
    between two programs on one computer, not yet with a server on the internet or with a game. What a program gets for an access point with a password, and
    the errors when a connection breaks off, has not been recorded.
    The network dialog connects now, also for ad hoc; how it looks and how long it takes has not been recorded either.
    `sceHttp` really asks web servers since 2026-12-29: pages, forms, redirects, pages in chunks, a proxy, and time limits. Tried with a
    server of our own and once with example.com, not yet with a game. No PSP recording shows an answered request, so this follows the
    rules of HTTP and the public headers.
    Left: `https` on Linux (gives the error for a failed secure connection), passwords and stored pages in `sceHttp`, `sceSsl`; `sceNp*` (30)
    answers "not signed in", since Sony's servers are gone.
31. [ ] **Devices (about 60).** Camera (45), microphone, GPS: first as "not connected", which games accept, then real ones.
    Done 2026-12-29: `sceUsb` says that no cable is connected, knows which drivers were started, and really waits. Since then
    the camera and the GPS receiver (2027-01-01) answer as on a PSP without one, and the microphone hears silence. Left: real ones.

Not possible without Sony's keys, so these stay refusals: `sceAmctrl_driver`, `sceChnnlsv`, `sceNpDrm`, `scePauth`, `sceChkreg_driver`
(about 27 NIDs).

### Test groups measured for the first time
Not part of the totals above; first run on 2026-12-28 with a time limit of 20 seconds per test:

| Group | Tests | Pass | Fail | Other |
|-------|------:|-----:|-----:|------:|
| `me` | 6 | 0 | 0 | 6 |
| `hle` | 1 | 1 | 0 | 0 |
| `loader` | 1 | 1 | 0 | 0 |
| `malloc` | 1 | 1 | 0 | 0 |
| `mstick` | 1 | 1 | 0 | 0 |

### Remaining differences in groups that mostly pass
- `cpu`: 13 of 56 (branches in delay slots, the data cache, prefixes that a PSP does not expect).
- `display/hcount` passes only sometimes (measured 2026-12-29): the longest gap between two readings is a few lines too long.
- `gpu`: 16 of 116; `threads`: 21 of 165, mostly the time single calls take; `io`, `misc` and others: 13 of 39.
  Look at them when a game shows the same symptom.
- VSH menu work (see the VSH track below). The largest gray areas have almost no public documentation, so raising the
  NID count is not a goal in itself.

**Order of work** (a game needs all of the first block):
1. *A game starts:* 15, 16, 17, 18
2. *A game can be played:* 13 (videos), 26, 19, 14 (graphics card), 20
3. *It runs fast enough:* 21 with 4 (done)
4. *More games:* 24 (now first), 25 (done), 27, 22 (done), 23 (done)
5. *Online and extras:* 29, 30, 28, 31

Each task ends with the tables here updated and a push to `main`.

## v0.1.0 - Foundation (Done)
- [x] ELF32/PRX loader, relocations, `sceModuleInfo`, `.lib.ent`/`.lib.stub` parser
- [x] SHA-1 NID helper and registry
- [x] Allegrex integer + FPU/VFPU metadata decoder
- [x] Static recompiler (`anypsp-recomp`) emitting readable C++20 with delay-slot accuracy
- [x] `CpuContext`, `GuestMemory`, `DispatchTable`, fallback interpreter, `DiagnosticsReporter`
- [x] Core HLE PRX modules (`sceKernel`, `sceIo`, `sceDisplay`, `sceGe`, `sceCtrl`, `sceAudio`, `sceMedia`)
- [x] GE display-list parser & pluggable `GeBackend` interface
- [x] End-to-end synthetic ELF recompilation & native execution test
- [x] `tools/diagnostics.py` JSON summary CLI
- [x] Clean-room PSPSDK VSH/media NID tracer plugin (`tools/psp_vsh_tracer` -> `vsh_tracer.prx`) with CI build workflow
- [x] `tools/vsh_trace_report.py` - VSH trace vs. registry gap report (imports/exports, PSPLibDoc name resolution)
- [x] Trace-driven VSH NID catalog (`core/libs/prx/sceVshTraceCatalog`): **1,989 / 1,989** import NIDs **and 4,857 / 4,857 export NIDs** observed in the trace are registered
  - Imports: 207 hardware-NID aliases onto existing handlers, 102 implemented directly as stateful handlers (`sceVshHw`), 663 pending catalog entries, 1,017 already covered
  - Exports: 245 aliases onto existing handlers, 104 implemented directly as stateful handlers (`sceVshHw`), 1,148 pending catalog entries, 3,360 already covered
  - Pending imports: 608 libdoc placeholders, 52 undocumented, 3 named; pending exports: 1,148 (661 `scePaf` + VSH internal modules; 105 undocumented got synthetic `lib_XXXXXXXX` names)
  - Driver libraries export APIs under NIDs that are not `SHA-1(symbol_name)`; earlier catalogs keyed those names at the SHA-1 NID, so the trace-observed NIDs are now re-keyed (`vt_alias`) onto the handlers that already existed
- [x] Stateful VSH hardware/kernel driver layer (`core/libs/prx/sceVshHw/sce_vsh_hw.cpp`): 206 clean-room handlers registered at the trace-observed hardware import/export NIDs
  - `sceSyscon_driver` (95): battery voltage/charge/temp/cycle/capacity/AD channels/serial, AC/USB/WLAN/Bluetooth/HR/HDD/DVE/LCD/tachyon power rails and switches, hold/WLAN/BT/power/UMD/GSensor callbacks, polling/voltage/GSensor registers (clock/alarm registers and `BatteryGetInfo` left as safe stubs - layout undocumented)
  - `SysMemForKernel` (65): UID objects + UID type inheritance (`CreateUID`, `CreateUIDtype*`, `DeleteUID`, `GetUIDname`, `RenameUID`, `IsKindOf`), UID type lookup/removal, UID hold/release reference counting, search by name, partition heap allocation + free-size accounting, memory block query (`QueryMemoryBlockInfo`/`QueryMemoryInfo`/`QueryMemoryPartitionInfo`) + head address/partition max-free, resize/separate/joint, ID list + heap/system info, global `SceGameInfo` (220-byte layout synced to guest memory) shared by QTGP2/QTGP3, DNAS, compiled-SDK/compiler version, replace-UMD/reboot/DDR flags, registered get-ID callback dispatch, `sceKernelMemset`, gprof/gcov function slots, UID control-block views, system status, deterministic xorshift random value
  - `InterruptManagerForKernel` (9): nesting level, user interrupt stack, syscall table slot, user-mode handler acceptance, interrupt logging flags, sub-interrupt monitor registration (before/after callbacks)
  - `sceMeMemory_driver` (3) / `sceMeWrapper_driver` (7) / `sceMePower_driver` (2) / `sceMeCore_driver` (1): synthetic ME bump allocator + boot flag, wrapper init/end state and forwarded malloc/calloc/free, AVC clock select and AVC power control (synced with Syscon AVC power state)
  - `sceDdr_driver` (3), `sceI2c_driver` (7), `sceUmd` (8), `IoFileMgrForKernel` (4), `scePower_driver` (1), `sceGe_driver` (1): DDR power-down/PLL, I2C clock/transfer/reset, UMD drive status/Detect callback id/event flag/medium check/disc info/replace permit-prohibit state, VFS-backed `sceIoValidateFd`/`sceIoTerminateFd`/`sceIoAddHook` hook list/`sceIoGetUID`, synchronous power-request completion, EDRAM base address
- [x] Cooperative fibers on POSIX via `ucontext` (`getcontext`/`makecontext`/`swapcontext`), matching Win32 `CreateFiber`/`SwitchToFiber` interleaving (verified by the unit test on Linux CI); inline fallback remains for other platforms
- [x] `tools/progress.py` lambda blind spot fixed: the 4 inline-lambda handlers in `sce_kernel.cpp` are now named locals and counted
- [x] `tools/progress.py` no longer counts constant-return handlers as real: registrations are replayed in `register_all_prx_modules` order, alias helpers (`lookup_user_handler`, `vt_alias`) inherit their target's class, and handlers whose entire body only writes constants / halts are reclassified from Green to Yellow (**2,539** constant-return stubs found; headline real coverage 6,699 → 4,160, 22.14% → 13.77%)
- [x] Stateful kernel/utility batch: `ThreadManForUser` rewritten with real thread/sema/event-flag/mutex/LwMutex/VTimer/alarm/FPL/VPL/Mbx/MsgPipe/callback state (**155 / 159** real; TLS pool and `_sceKernelReturnFrom*` remain documented stubs); `Kernel_Library` (**17 / 19**) and `InterruptManager` (**9 / 9**) model CPU interrupt enable/suspend depth, top-level + sub-interrupt handler tables and `QueryIntrHandlerInfo`; `InterruptManagerForKernel` (**57 / 147**) and `IoFileMgrForKernel` (**24 / 67**) now alias those real handlers (Io exports share the VFS with `IoFileMgrForUser`); `sceUtility` (**39 / 104**) has per-dialog headless status machines (InitStart -> RUNNING -> Update -> FINISHED -> ShutdownStart -> NONE) and module load/unload bookkeeping. Headline: 30,223 declared / **4,429 real (14.65%)** / 5,253 offline (2,202 constant-return) / 20,541 pending raw NIDs; unit tests 3,177 checks / 0 failures
- [x] Firmware NID coverage and `scePaf` libraries (2026-12-28). `tools/import_firmware_nids.py` reads PSPLibDoc checkouts ([pspdev](https://github.com/pspdev/psplibdoc), its PR #11, [Spenon-dev](https://github.com/Spenon-dev/PSPLibDoc), [artart78](https://github.com/artart78/PSPLibDoc)) and generates `sceFirmwareNids`: 5,846 NIDs of 872 functions now reach the handler of the same name, and 3,015 raw entries got their public name (still pending). New code:
  - `sceGu`: the libgu/libgum copy inside `paf.prx`, recording real GE lists (all but the undocumented `sceGumSetMatrixStack` and `sceGuDebugPrint`)
  - `scePafStdio`: the printf family including `%f` and wide strings, `FILE` streams over the VFS, `qsort`/`bsearch` with guest comparison functions, `strtok`
  - `sceCcc`: UTF-8/UTF-16/Shift-JIS conversion with the program's own JIS tables (was constant returns)
  - `sceGe`: `sceGeBreak`/`Continue`, `sceGeGetMtx`, list ids, breakpoint table; `sceDriverState`: LCD controller modes and timings, scePower voltage/clock limits, RTC callback slot
  - `tools/progress.py` counts the final state of each (library, NID) once, as the registry does, and reports distinct functions next to NIDs
- [x] Missing library search (2026-12-28). Every library of five PSPLibDoc databases (including PSPgo and the Vita's PSP emulator), PPSSPP, JPCSP, PSPSDK, rust-psp, uOFW, prxtool, PSPLINK, ARK-4, PRO CFW and Adrenaline was compared with the registry. Added as names only: `sceBase64` (imported by `libhttp` of firmware 1.00-1.52), `sceFpu`, and 37 libraries of custom firmware and PSPLINK. JPCSP's remaining library names are its own class names for `*_driver` libraries that were already declared; PPSSPP's `PopsBootCalls`/`pspeDebug` and ARK-4's `VitaCompat` have no documented exports. With code:
  - `sceCustomFirmware`: `SysclibForUser` (ARK-4's user C library), `SystemCtrl*` settings, load-exec, clock, deflate/gzip/LZ4, and `KUBridge` memory access, kernel calls and init queries
  - `sce_extra_exports.cpp`: `sceNetHtonl` family, `sceCtrl` 3.71 NIDs and other single exports PSPLibDoc lacks
  - `sceKernelFreePartitionMemory` returns memory to the heap (it was never reused before)
- [x] Real program bring-up (2026-12-28): programs built with the public PSPSDK toolchain run natively, including all 33 `gu` graphics samples tried from the SDK (four showed an empty scene; three of them were fixed in task 11). This needed:
  - Guest threads on their own stacks with priorities, blocking waits, timeouts, callbacks, alarms, vblank interrupts and a program exit that really stops (`run_guest_main`)
  - Arguments 5-8 read from `$t0`-`$t3` (PSP EABI) instead of the stack in `sceIoLseek`, `sceMpeg`, `sceMp3`, `sceParseHttp`, `sceDeflt` and `__udivmoddi4`
  - Float branches (`bc1f`/`bc1t`), which the emitter had turned into `if (false)`; FPU instructions and `switch` jump tables are now translated natively
  - The interpreter stopping at the end of a function it was entered in the middle of
  - A software GE that draws into the guest's own color/depth buffers: depth/stencil/alpha/color tests, clear mode, culling, blending, logic ops, fog, lighting, skinning, morphing, texture matrix/environment mapping, swizzled/paletted/DXT textures, block transfers, signals and finish callbacks
- [x] `sceSasCore` mixer: VAG, PCM and ATRAC3 voices, pitch, ADSR envelopes, noise/square/triangle waves, reverb, pause/end flags
- [x] `ThreadManForKernel` (**138 / 150**) shares the `ThreadManForUser` handlers; `SysclibForKernel` (**38 / 44**) string/memory/printf functions; `SysMemForKernel` heaps; `UtilsForKernel` gzip/deflate
- [x] All decoded MIPS, FPU and VFPU instructions are executed by the interpreter

## v0.2.0 - Bring-up & VFPU
- [x] Full VFPU support: every instruction runs (task 2); the common ones are native code (task 4)
- [ ] Jump-table recovery improvements for switch statements (CFG is now seeded from split `HI16`/`LO16` relocations and post-`jr ra` prologues, +40 functions on `psp-rust-raytracer`)
- [x] Cooperative fiber/thread switching across Windows Fibers & POSIX `ucontext` (Win32 `CreateFiber`/`SwitchToFiber` + POSIX `getcontext`/`makecontext`/`swapcontext`; inline fallback only on other platforms)
- [ ] Expanded `sceKernel` / `sceIo` / `sceRtc` / `sceUtils` NID coverage (stateful `sceKernel` memory/thread APIs, `sceFont`, `sceMp3`, `sceAtrac3plus`, VSH Syscon/SysMem driver state landed; VSH trace still shows 663 pending imports, largest `scePaf` 270, `vsh` 49, `sceVshBridge` 43, `sceUmdMan_driver` 35, `sceMgr_driver` 32, `SysMemForKernel` 31, `LoadCoreForKernel` 9, `ModuleMgrForKernel` 9)

## v0.3.0 - Graphics & Media
- [x] Drawing on the graphics card, task 14: Direct3D 11 (software `SoftwareGeBackend` landed: 3D MVP + near-clip + viewport, scissor clipping, Z-test, alpha blend, RGB565/5551/4444 framebuffer flush to VRAM, textured `GU_SPRITES` with vertex-color modulation, GE vertex stride alignment, signed 8-bit positions, incremental `sceGeListUpdateStallAddr` execution)
- [x] Texture swizzling & CLUT decoding
- [ ] Optional SDL2 input & audio backends, task 14 (`sceAudio` plays through Win32 `waveOut` in `host_audio.cpp`, the place to add another backend; `sceCtrl` samples are injectable; an optional SDL2 front-end is still open)
- [x] `sceMpeg` video decoding, task 13 (`sceAtrac3plus`, `sceMp3` and `sceAudiocodec` decode since task 12)
- [x] Procedural VSH music visualizer renderer (`core/audio/music_visualizer.*`: 256-point FFT, Wave Ribbon / Spectrum Bars / Oscilloscope modes)

## VSH bring-up track (from the real VSH trace capture)
Capture facts (own PSP, ARK-4/PRO, plain-text `vsh_trace.log`):
- 66 unique modules loaded (`sceSystemMemoryManager` ... `sysconf_plugin_module`), 14,750 lines
- Display snapshot: `480x272 fmt=3 bufW=512 fb=0x04000000 btns=0x02000000 cpu=333 bus=166 bat=90% chg=0`
- Imports: 124 libraries / 1,989 unique NIDs - **100.00%** registered (1,017 already covered + 102 stateful `sceVshHw` handlers + 207 aliases + 663 pending)
- Exports: 143 libraries / 4,857 unique NIDs - **100.00%** registered (3,360 already covered + 104 stateful `sceVshHw` handlers + 245 aliases + 1,148 pending)

Open VSH items (general emulation work moved to the plan at the top; the counts are from the 2026-12-27 trace report and predate the firmware NID import):
- [ ] Implement stateful handlers for the 663 pending imports. Largest groups: `scePaf` 270, `vsh` 49, `sceVshBridge` 43, `sceUmdMan_driver` 35, `sceMgr_driver` 32, `SysMemForKernel` 31, `sceAta_driver` 27, `sceMgVideo_driver` 24, `sceMSAudio_driver` 22, `sceVshCommonGui` 19, `sceVshCommonUtil` 19
- [ ] Upgrade the remaining **30 import aliases** + **33 export aliases** that still resolve to `*_ok`-style safe stubs. Imports: `LoadCoreForKernel` 14 (module load/link/register/lock, executable probing), `InterruptManagerForKernel` 5 (handler callbacks, syscall RA/query), `ModuleMgrForKernel` 4 (reboot phases, search by name), `sceSyscon_driver` 4 (clock/alarm registers), `SysMemForKernel` 3 (UID function dispatch, memmove-with-fill). Exports: `SysMemForKernel` 11 (memory-size handles, UID function lookup/call, API evaluation, size-lock memory), `(syslib)` 5 (module_start/stop/reboot), `InterruptManagerForKernel` 4 (sub-interrupt handler info, context hooks, unsupported handler), `LoadCoreForKernel` 4, `InitForKernel` 3, `sceUmd` 3 (wait/cancel drive stat), `ModuleMgrForKernel` 1, `IoFileMgrForKernel` 1 (FD debug info), `sceSyscon_driver` 1 (battery info)
- [ ] Implement the 1,148 pending export NIDs (VSH-internal module APIs; 661 are `scePaf`) with real semantics where public documentation exists; keep the rest honestly pending
- [ ] Replace documented `scePaf` placeholders (`scePaf_XXXXXXXX`, 270 imports + 661 exports) with real implementations where semantics are public; keep the rest honestly pending
- [ ] The 52 undocumented imports (`InterruptManagerForKernel`, `LoadCoreForKernel`, `ModuleMgrForKernel`, ...) and their export counterparts need empirical probing on hardware - do not invent behavior
- [ ] Expand the `sceVshHw` state model once more trace captures are available: Syscon clock/alarm register format and `BatteryGetInfo`, real battery percentage updates / AC plug events, memory block query/resize/joint/separate layouts, load-core module table, `sceKernelMemmoveWithFill` fill semantics and the `sceKernelMemory*Size` handle layouts
- [ ] Merge additional VSH session traces (Settings, browser, Music, Remote Play, sleep/wake, WLAN/USB/MS/UMD events) into the catalog analysis; keep each raw log local and commit only derived NID/name observations
- [ ] Promote the remaining stub-target aliases by extending `tools/vsh_trace_report.py` to flag `*_ok` targets automatically (it already detects inline lambdas and now reports per-library gaps)

### Regenerating these numbers
```bash
python tools/progress.py --write docs/dev/PROGRESS.md --write-svg docs/dev/progress-map.svg
python tools/vsh_trace_report.py --trace <path/to/vsh_trace.log> \
    --libdoc-dir <dir with PSPLibDoc_6.60.xml / PSPGoLibDoc_6.61.xml / ePSPVitaLibDoc_3.73.xml> \
    --markdown vsh_report.md --json vsh_report.json
```
PSPLibDoc XMLs are public metadata from `Spenon-dev/PSPLibDoc`; no Sony firmware or
assets are needed. Keep `vsh_trace.log` out of public commits.
