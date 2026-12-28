# at3_standalone

ATRAC3 and ATRAC3+ decoder of [FFmpeg](https://ffmpeg.org), extracted by
[PPSSPP](https://github.com/hrydgard/ppsspp/tree/master/ext/at3_standalone), at PPSSPP
commit `e125f0007aa663a98cbe64de060fff2869d41044`.

The files from FFmpeg are under the GNU Lesser General Public License 2.1 or later (see
`LICENSE`). `at3_decoders.h` and `compat.h` are PPSSPP's, under the GNU General Public License
2.0 or later. All of them are unchanged. Left out: `aac_defines.h` (unused), `compat.cpp` (needs
PPSSPP's log) and the build file.

`shim/` is AnyPSP's own and replaces the three PPSSPP headers and functions that the decoder needs.
