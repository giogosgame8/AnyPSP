# Filesystem HLE

The `IoFileMgrForUser` file operations use a host directory configured by
`set_vfs_root`. The `ms0:` and `disc0:` devices map to its `ms0` and
`disc0` subdirectories. Setting the root creates the memory-stick directory.
Relative paths use the current device and directory. Explicit device paths
start at that device's root. Resolved paths are checked against the device
root to reject traversal outside it.

Open flags support read, write, read/write, create, exclusive create, truncate,
and append. Directory reads and stat calls return the PSP structure layout.
`sceIoChstat` supports size, permissions/read-only state, and access and
modification times. Creation time can be changed on Windows. On POSIX, the
creation time is reported when available on macOS and is zero on Linux.
Device-private stat data is not supported.

Async operations currently execute immediately on the host. Their results
remain pending until collected through the async status APIs, and an async
close releases the descriptor when its result is collected. Actual I/O
timing and callback delivery are not emulated. Device-specific ioctl and
devctl commands and device assignment remain incomplete.

The structure and flag definitions follow the
[PSPSDK file I/O headers](https://pspdev.github.io/pspsdk/group__FileIO.html)
and [SceIoStat](https://pspdev.github.io/pspsdk/structSceIoStat.html).
