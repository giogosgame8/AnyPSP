// Part of AnyPSP, not of FFmpeg.
#pragma once

#include <libavcodec/avcodec.h>

/// Decodes only the first frame in `packet`. Returns how many bytes it took, or a negative error.
/// The public functions of FFmpeg do not tell. `frame` has data when `*got_frame` is not 0.
int anypsp_decode_one(AVCodecContext* context, AVFrame* frame, int* got_frame, AVPacket* packet);
