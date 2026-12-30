// Port 1927 (host code round, 2026-12-28): what no movie of this shim can reach in devkitPro's FFmpeg 7.1, answered here, so that the partial
// link does not take the files that do it (as port 1494 did with the tables of all codecs): 130 KB of the program of a port with movies.
// The archives' members are whole files: every function that another file of the link names must be here, or the file comes back and the
// link stops at a function defined twice. So only for the versions that this was read from; another FFmpeg is linked as it is.
// -DNXV_WHOLE_FFMPEG: as it is too.
//
// Read out of the linked library by tools/tests/nxvideo_less_test.py: the decoders' option tables hold no default that is given as text, the
// descriptions below are the library's, the files named are gone.
#pragma once

#include <libavcodec/version.h>
#include <libavutil/version.h>

#if LIBAVCODEC_VERSION_INT == AV_VERSION_INT(61, 19, 100) && LIBAVUTIL_VERSION_INT == AV_VERSION_INT(59, 39, 100) && !defined(NXV_WHOLE_FFMPEG)

#include <libavcodec/avcodec.h>
#include <libavcodec/codec_desc.h>
#include <libavutil/error.h>
#include <libavutil/eval.h>
#include <libavutil/log.h>
#include <libavutil/parseutils.h>

#include "qpel_one.h"

// 1. Options given as text (parseutils.o, eval.o, avsscanf.o and what they bring: random_seed.o, sha.o; 49 KB). The shim gives no options, and
// no decoder here has a default in words. opt.o calls these for av_opt_set and its like only.
int av_parse_video_size(int *width, int *height, const char *text) { return AVERROR(ENOSYS); }
int av_parse_video_rate(AVRational *rate, const char *text) { return AVERROR(ENOSYS); }
int av_parse_color(uint8_t *rgba, const char *text, int size, void *log) { return AVERROR(ENOSYS); }
int av_parse_time(int64_t *time, const char *text, int duration) { return AVERROR(ENOSYS); }
int av_expr_parse_and_eval(double *result, const char *text, const char *const *names, const double *values, const char *const *names1,
                           double (*const *functions1)(void *, double), const char *const *names2,
                           double (*const *functions2)(void *, double, double), void *opaque, int offset, void *log) {
  *result = 0;
  return AVERROR(ENOSYS);
}
int av_sscanf(const char *text, const char *format, ...) { return 0; }  // (a sound layout by its name)

// 2. The descriptions of the three codecs (codec_desc.o: 520 of them, 25 KB with their names).
extern const AVProfile ff_hevc_profiles[], ff_h264_profiles[], ff_vc1_profiles[];
static const AVCodecDescriptor nxv_descriptors[] = {
    {AV_CODEC_ID_H264, AVMEDIA_TYPE_VIDEO, "h264", "H.264 / AVC / MPEG-4 AVC / MPEG-4 part 10",
     AV_CODEC_PROP_LOSSY | AV_CODEC_PROP_LOSSLESS | AV_CODEC_PROP_REORDER | AV_CODEC_PROP_FIELDS, NULL, ff_h264_profiles},
    {AV_CODEC_ID_WMV3, AVMEDIA_TYPE_VIDEO, "wmv3", "Windows Media Video 9", AV_CODEC_PROP_LOSSY | AV_CODEC_PROP_REORDER, NULL,
     ff_vc1_profiles},
    {AV_CODEC_ID_HEVC, AVMEDIA_TYPE_VIDEO, "hevc", "H.265 / HEVC (High Efficiency Video Coding)", AV_CODEC_PROP_LOSSY | AV_CODEC_PROP_REORDER,
     NULL, ff_hevc_profiles},
};
const AVCodecDescriptor *avcodec_descriptor_get(enum AVCodecID id) {
  for (size_t i = 0; i < sizeof(nxv_descriptors) / sizeof(nxv_descriptors[0]); ++i)
    if (nxv_descriptors[i].id == id) return &nxv_descriptors[i];
  return NULL;
}

// 3. The quarter-sample motion of MPEG-4 (qpeldsp.o, 78 KB) as one function: qpel_one.h.
void ff_qpeldsp_init(NxvQpelTables *tables) { nxv_qpel_tables(tables); }
void ff_put_pixels8x8_c(uint8_t *dst, const uint8_t *src, ptrdiff_t stride) {
  for (int r = 0; r < 8; ++r, dst += stride, src += stride) memcpy(dst, src, 8);
}
void ff_put_pixels8_l2_8(uint8_t *dst, const uint8_t *a, const uint8_t *b, int dst_stride, int a_stride, int b_stride, int h) {
  for (; h > 0; --h, dst += dst_stride, a += a_stride, b += b_stride)
    for (int c = 0; c < 8; ++c) dst[c] = (uint8_t)((a[c] + b[c] + 1) >> 1);
}

// 4. Functions that only other codecs or other settings call: MPEG-4's own (mpeg4videodec.o: sprites, the studio profile, its headers; calls from
// files that the H.263 family shares), the inverse transforms of idct_algo INT and FAAN and of lowres (jrevdct.o, faanidct.o; the shim leaves both
// settings at 0), and Snow's wavelets (snow_dwt.o), which only an encoder's comparison of blocks would call.
static __attribute__((noreturn, cold)) void nxv_never(void) {
  av_log(NULL, AV_LOG_PANIC, "nxvideo: a function of FFmpeg that was left out was called (nxvideo_less.h)\n");
  abort();
}
#define NXV_NEVER(name) void name(void) __attribute__((alias("nxv_never")));
NXV_NEVER(ff_mpeg4_mcsel_motion)
NXV_NEVER(ff_mpeg4_decode_studio)
NXV_NEVER(ff_mpeg4_decode_studio_slice_header)
NXV_NEVER(ff_mpeg4_decode_picture_header)
NXV_NEVER(ff_mpeg4_decode_video_packet_header)
NXV_NEVER(ff_mpeg4_decode_partitions)
NXV_NEVER(ff_mpeg4_pred_ac)
NXV_NEVER(ff_mpeg4_workaround_bugs)
NXV_NEVER(ff_mpeg4_frame_end)
NXV_NEVER(ff_j_rev_dct)
NXV_NEVER(ff_j_rev_dct4)
NXV_NEVER(ff_j_rev_dct2)
NXV_NEVER(ff_j_rev_dct1)
NXV_NEVER(ff_jref_idct_put)
NXV_NEVER(ff_jref_idct_add)
NXV_NEVER(ff_faanidct)
NXV_NEVER(ff_faanidct_put)
NXV_NEVER(ff_faanidct_add)
void ff_dsputil_init_dwt(void *compare) {}

#endif
