# FFmpeg decoders

The H.264, AAC and JPEG decoders of [FFmpeg](https://ffmpeg.org) 7.1.1, for the PSP's video and music libraries.
License: LGPL 2.1 or later (`COPYING.LGPLv2.1`).

- Source: `https://ffmpeg.org/releases/ffmpeg-7.1.1.tar.xz`,
  SHA-256 `733984395e0dbbe5c046abda2dc49a5544e7e0e1e2366bba849222ae9e3a03b1`.
- The files are unchanged. Only those that the three decoders need are here.
- `config/` was written by
  `configure --toolchain=msvc --disable-everything --disable-programs --disable-doc --disable-avdevice --disable-avformat
  --disable-avfilter --disable-swscale --disable-swresample --disable-postproc --disable-network --disable-autodetect
  --disable-asm --disable-w32threads --disable-pthreads --disable-debug --enable-decoder=h264,aac,mjpeg`.
  In `config.h` the lines with `ANYPSP_WINDOWS` were changed by hand, so that one file works on every system.
- `CMakeLists.txt` replaces FFmpeg's own build.
