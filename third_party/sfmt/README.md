# SFMT reference implementation

The files in this directory come from
[MersenneTwister-Lab/SFMT](https://github.com/MersenneTwister-Lab/SFMT/tree/d69c91790297344980d1bd5de826b15a1047821c)
at commit `d69c91790297344980d1bd5de826b15a1047821c`.
The 3-clause BSD license is in `LICENSE.txt`.
The imported header has one trailing space removed.

AnyPSP builds the portable scalar implementation with `SFMT_MEXP=19937`.
The PSP HLE adapter is in `core/libs/prx/sceCrypto/sce_sfmt.cpp`.
The unit tests use the published SFMT.19937.out.txt vectors from the
same upstream revision.
