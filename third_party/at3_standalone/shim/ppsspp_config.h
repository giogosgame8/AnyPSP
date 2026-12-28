// Stand-in for PPSSPP's header of this name: the processor the decoder is built for.
#pragma once

#define PPSSPP_ARCH(feature) (PPSSPP_ARCH_##feature)

#if defined(_M_X64) || defined(__x86_64__)
#define PPSSPP_ARCH_AMD64 1
#define PPSSPP_ARCH_SSE2 1
#else
#define PPSSPP_ARCH_AMD64 0
#define PPSSPP_ARCH_SSE2 0
#endif
#define PPSSPP_ARCH_X86 0

#if defined(_M_ARM64) || defined(__aarch64__)
#define PPSSPP_ARCH_ARM64 1
#define PPSSPP_ARCH_ARM_NEON 1
#else
#define PPSSPP_ARCH_ARM64 0
#define PPSSPP_ARCH_ARM_NEON 0
#endif
