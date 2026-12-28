// Part of AnyPSP, not of FFmpeg.
#include "anypsp_decode.h"

#include "libavcodec/codec_internal.h"

int anypsp_decode_one(AVCodecContext* context, AVFrame* frame, int* got_frame, AVPacket* packet) {
    *got_frame = 0;
    av_frame_unref(frame);
    return ffcodec(context->codec)->cb.decode(context, frame, got_frame, packet);
}
