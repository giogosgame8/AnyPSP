# zlib inflate sources

These files are from [zlib 1.4](https://github.com/madler/zlib/tree/99623ef7097352da7993ba614161fd6a311e046e).
The upstream license is in `LICENSE`. Only the sources needed for inflation
and checksums are compiled. Symbols are prefixed with `Z_PREFIX` to avoid
collisions with other libraries using zlib.
