/* FFmpeg configuration for Nintendo Switch (Horizon, aarch64, devkitA64).
 *
 * The Xenia FFmpeg fork ships one config header per desktop/mobile OS and none
 * for Horizon. Linux/aarch64 is the closest: same CPU features (NEON, ARMv8,
 * inline assembly) and pthreads, which libnx provides. Only what Horizon lacks
 * is turned off. Verified by compiling every libavutil and libavcodec source
 * the SDK builds (NEON .S files included) with devkitA64. */
#pragma once
#include "config_linux_aarch64.h"

#undef HAVE_SCHED_GETAFFINITY
#define HAVE_SCHED_GETAFFINITY 0
#undef HAVE_MMAP
#define HAVE_MMAP 0
#undef HAVE_SYSCONF
#define HAVE_SYSCONF 0
/* hexic2-nx (2026-11-04): WMA v2, the music of both Hexic games (audio/wma_player.cpp). The Linux header has it off, the Windows one on;
 * its sources are already built, and WMA Pro already selects what it needs (mdct, sinewin, wma_freqs). */
#undef CONFIG_WMAV2_DECODER
#define CONFIG_WMAV2_DECODER 1
/* pgr3-nx (2026-12-01): MP3, Project Gotham Racing 3's front-end music in title playlists (audio/wma_player.cpp's
 * PlayMpegAudio). On in the Windows header; the MPEG audio sources are already built (sdk/thirdparty/CMakeLists.txt),
 * and ffmpeg-overlay's codec and parser lists name these decoders and the parser under their flags. */
#undef CONFIG_MPEGAUDIO
#define CONFIG_MPEGAUDIO 1
#undef CONFIG_MPEGAUDIODSP
#define CONFIG_MPEGAUDIODSP 1
#undef CONFIG_MPEGAUDIOHEADER
#define CONFIG_MPEGAUDIOHEADER 1
#undef CONFIG_MP3FLOAT_DECODER
#define CONFIG_MP3FLOAT_DECODER 1
#undef CONFIG_MP3_DECODER
#define CONFIG_MP3_DECODER 1
#undef CONFIG_MPEGAUDIO_PARSER
#define CONFIG_MPEGAUDIO_PARSER 1
