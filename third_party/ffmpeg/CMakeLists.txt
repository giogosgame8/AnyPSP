# The H.264, AAC and JPEG decoders of FFmpeg. See README.md.

# The sources count on the optimizer to drop code that the configuration turns off.
if(MSVC)
    set(CMAKE_C_FLAGS_DEBUG "/O2 /Zi")
else()
    set(CMAKE_C_FLAGS_DEBUG "-O1 -g")
endif()

add_library(anypsp_ffmpeg STATIC
    anypsp_decode.c
    libavcodec/aac/aacdec.c
    libavcodec/aac/aacdec_ac.c
    libavcodec/aac/aacdec_float.c
    libavcodec/aac/aacdec_lpd.c
    libavcodec/aac/aacdec_tab.c
    libavcodec/aac/aacdec_usac.c
    libavcodec/aacps_common.c
    libavcodec/aacps_float.c
    libavcodec/aacpsdsp_float.c
    libavcodec/aacsbr.c
    libavcodec/aactab.c
    libavcodec/adts_header.c
    libavcodec/allcodecs.c
    libavcodec/aom_film_grain.c
    libavcodec/atsc_a53.c
    libavcodec/avcodec.c
    libavcodec/bitstream_filters.c
    libavcodec/blockdsp.c
    libavcodec/bsf.c
    libavcodec/cabac.c
    libavcodec/cbrt_data.c
    libavcodec/codec_desc.c
    libavcodec/codec_par.c
    libavcodec/decode.c
    libavcodec/encode.c
    libavcodec/error_resilience.c
    libavcodec/exif.c
    libavcodec/faanidct.c
    libavcodec/get_buffer.c
    libavcodec/golomb.c
    libavcodec/h2645_parse.c
    libavcodec/h2645_sei.c
    libavcodec/h2645_vui.c
    libavcodec/h2645data.c
    libavcodec/h264_cabac.c
    libavcodec/h264_cavlc.c
    libavcodec/h264_direct.c
    libavcodec/h264_loopfilter.c
    libavcodec/h264_mb.c
    libavcodec/h264_parse.c
    libavcodec/h264_picture.c
    libavcodec/h264_ps.c
    libavcodec/h264_refs.c
    libavcodec/h264_sei.c
    libavcodec/h264_slice.c
    libavcodec/h264chroma.c
    libavcodec/h264data.c
    libavcodec/h264dec.c
    libavcodec/h264dsp.c
    libavcodec/h264idct.c
    libavcodec/h264pred.c
    libavcodec/h264qpel.c
    libavcodec/h274.c
    libavcodec/hpeldsp.c
    libavcodec/idctdsp.c
    libavcodec/jpegtables.c
    libavcodec/jrevdct.c
    libavcodec/kbdwin.c
    libavcodec/lcevcdec.c
    libavcodec/mathtables.c
    libavcodec/me_cmp.c
    libavcodec/mjpegdec.c
    libavcodec/mjpegdec_common.c
    libavcodec/mpeg4audio.c
    libavcodec/mpeg4audio_sample_rates.c
    libavcodec/options.c
    libavcodec/packet.c
    libavcodec/profiles.c
    libavcodec/refstruct.c
    libavcodec/sbrdsp.c
    libavcodec/simple_idct.c
    libavcodec/sinewin.c
    libavcodec/startcode.c
    libavcodec/threadprogress.c
    libavcodec/tiff_common.c
    libavcodec/utils.c
    libavcodec/videodsp.c
    libavcodec/vlc.c
    libavutil/ambient_viewing_environment.c
    libavutil/avsscanf.c
    libavutil/avstring.c
    libavutil/bprint.c
    libavutil/buffer.c
    libavutil/channel_layout.c
    libavutil/cpu.c
    libavutil/dict.c
    libavutil/display.c
    libavutil/error.c
    libavutil/eval.c
    libavutil/film_grain_params.c
    libavutil/float_dsp.c
    libavutil/frame.c
    libavutil/hwcontext.c
    libavutil/imgutils.c
    libavutil/log.c
    libavutil/log2_tab.c
    libavutil/mastering_display_metadata.c
    libavutil/mathematics.c
    libavutil/mem.c
    libavutil/opt.c
    libavutil/parseutils.c
    libavutil/pixdesc.c
    libavutil/random_seed.c
    libavutil/rational.c
    libavutil/reverse.c
    libavutil/samplefmt.c
    libavutil/sha.c
    libavutil/stereo3d.c
    libavutil/time.c
    libavutil/timecode.c
    libavutil/tx.c
    libavutil/tx_double.c
    libavutil/tx_float.c
    libavutil/tx_int32.c
    libavutil/utils.c
    libavutil/video_enc_params.c
)
set_target_properties(anypsp_ffmpeg PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON C_EXTENSIONS ON)
target_include_directories(anypsp_ffmpeg SYSTEM PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/config)
target_compile_definitions(anypsp_ffmpeg PRIVATE HAVE_AV_CONFIG_H)
if(WIN32)
    target_compile_definitions(anypsp_ffmpeg PRIVATE _USE_MATH_DEFINES _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_WARNINGS
        _WIN32_WINNT=0x0A00 WIN32_LEAN_AND_MEAN)
    target_link_libraries(anypsp_ffmpeg PUBLIC bcrypt user32 ole32)
else()
    target_compile_definitions(anypsp_ffmpeg PRIVATE _GNU_SOURCE _ISOC11_SOURCE _FILE_OFFSET_BITS=64)
    target_sources(anypsp_ffmpeg PRIVATE libavutil/file_open.c) # reads /dev/urandom
    target_link_libraries(anypsp_ffmpeg PUBLIC m)
endif()
if(MSVC)
    target_include_directories(anypsp_ffmpeg PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/compat/atomics/win32)
    target_compile_options(anypsp_ffmpeg PRIVATE /w /utf-8) # not our code
else()
    target_compile_options(anypsp_ffmpeg PRIVATE -w) # not our code
endif()
