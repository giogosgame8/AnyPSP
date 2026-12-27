# Music browser and common library

The [PSPLibDoc browser catalog](https://pspdev.github.io/psplibdoc/modules/music_browser.prx_music_browser.html)
lists NIDs and firmware correspondences. It does not describe the behavior of
the browser exports. The 203 catalog entries span historical firmware versions
and are not 203 functions in a single firmware. They remain pending.

The [common library catalog](https://pspdev.github.io/psplibdoc/modules/music_common.prx_music_common.html)
identifies four non-obfuscated `paf::MusicAlarmTime` accessors by their C++
name hashes in firmware 3.00. The HLE handlers model their time and enable
values per guest address space and object address. They infer the logical
behavior from the method names and parameter types. Widget construction,
rendering, object lifetime and hardware behavior are unverified. These
handlers do not implement the browser or establish newer firmware aliases.
New objects at reused addresses retain their modeled values until set again.

For browser investigation, see the [PSP capture guide](../../tools/psp_music_browser_capture/README.md).
The capture plugin can record interface metadata and, with an opt-in file,
browser executable text for local analysis. Keep firmware captures and
disassembly out of the repository. The static analyzer reports export offsets
and possible control flow, which still require ABI and behavior verification.

## MP3 playback

`sceMp3` uses the CC0 [minimp3](https://github.com/lieff/minimp3) decoder
for streaming and low-level MP3 decoding. The HLE maps the guest input ring
and writes stereo signed 16-bit PCM into the supplied output buffer. It
reports stream offsets and tracks decoded samples. Frame counts are estimated
from the initial bitrate. Frame seeking supports previously decoded positions.
The decoder keeps sparse state snapshots and up to 64 MiB of compressed data
per handle to restore the bit reservoir. Beyond that cache, seeking can
request an earlier checkpoint and decode forward. Hardware timing and exact
PSP error behavior remain unverified.
