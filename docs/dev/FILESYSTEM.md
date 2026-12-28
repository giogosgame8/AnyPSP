# Filesystem HLE

The `IoFileMgrForUser` file operations use a host directory configured by
`set_vfs_root`, with one folder per device: `ms0`, `disc0`, `flash0`, `flash1`
and `host0`. Setting the root creates the memory-stick folders `ms0/PSP/GAME`
and `ms0/PSP/SAVEDATA`. Programs start in `ms0:/PSP/GAME/HOMEBREW`.

A path without a device starts from the current directory, even when it begins
with a slash. Case is ignored, and files of the memory stick are also found by
their 8.3 short names (`LONGFI~1.TXT`), which `sceIoDread` reports through
`d_private`. Resolved paths are checked against the device root to reject
traversal outside it.

## Discs

`disc0:` reads an ISO 9660 image when there is one: `disc0.iso` or `disc0.cso`
in the root, or the file given with `--disc` (`set_disc_image`). Otherwise it
is the plain `disc0` folder. `disc_image.cpp` reads plain images and CSO
version 0 and 1. Images are the user's own; none belong in this repository.

- `st_private[0]` of a file is its first sector, and `disc0:/sce_lbn0x<sector>_size0x<bytes>`
  opens a file by sector.
- `umd0:` or `umd1:` alone is the disc in units of sectors. With a file name it is
  the disc in units of bytes.
- `sceUmd*` keeps the drive's state in an event flag. There is always a disc in it.

## Files

Open flags support read, write, read/write, create, exclusive create, truncate,
and append. Directory reads and stat calls return the PSP structure layout.
`sceIoChstat` supports size, permissions/read-only state, and access and
modification times. Creation time can be changed on Windows. On POSIX, the
creation time is reported when available on macOS and is zero on Linux.

Operations that reach a device let other threads run. They take 50 microseconds
plus one for every 10 bytes, which is not measured on hardware. An
asynchronous operation runs on a kernel thread with the priority set by
`sceIoChangeAsyncPriority`; its result stays until it is collected, and the
file's callback is notified at the end.

`sceIoIoctl` and `sceIoDevctl` know the common commands of discs and memory
sticks (sectors, sizes, seeks, insertion callbacks, free space, moving files)
and return `0x80020325` for others. Programs cannot add their own device
drivers (`sceIoAddDrv`), and `sceIoAssign` does nothing.

## Save data

`sceUtilitySavedata*` keeps each save in `ms0/PSP/SAVEDATA/<game><save>/`, with the data file, the
pictures and `PARAM.SFO` (`param_sfo.cpp`). All 23 modes work; `savedata.cpp` has the parameter
offsets. Error codes and sizes follow recordings from hardware (pspautotests `utility/savedata`).

A PSP encrypts protected files with keys that AnyPSP does not have and must not contain. Here they
are stored as they are. `SAVEDATA_FILE_LIST` holds the first 16 bytes of a SHA-1 over the protection
type, the program's key and the data, so a wrong key and a damaged file are still noticed. Saves
from a real PSP are therefore reported as damaged. Names that would leave the save folder are refused.

The structure and flag definitions follow the
[PSPSDK file I/O headers](https://pspdev.github.io/pspsdk/group__FileIO.html)
and [SceIoStat](https://pspdev.github.io/pspsdk/structSceIoStat.html).
