# MP3 decoder test signal

`mp3_sine_997hz.mp3` is a synthetic 997 Hz test tone, generated locally with
FFmpeg and libmp3lame. It contains no recording or musical composition.
It can be regenerated with

```sh
ffmpeg -f lavfi -i "sine=frequency=997:sample_rate=44100:duration=0.25" -ac 2 -c:a libmp3lame -b:a 128k -write_xing 0 -id3v2_version 0 -f mp3 mp3_sine_997hz.mp3
```
