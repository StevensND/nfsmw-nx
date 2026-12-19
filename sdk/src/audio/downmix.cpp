/**
 * @file        audio/downmix.cpp
 * @brief       Output-stage mix parameters: 5.1 fold, 5.1 matrix and master gain
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */
#include <cstdint>
#include <cstring>
#include <mutex>
#include <rex/cvar.h>

#include <rex/audio/downmix.h>

// blur-nx (2026-11-13): StereoFrameGain (downmix.h).
REXCVAR_DEFINE_DOUBLE(audio_stereo_frame_gain, 1.0, "Audio",
                      "Gain of the stereo fold for a frame whose channels 2-5 are silent (a title mixing stereo into "
                      "the 5.1 frame: Blur with audio_stereo_mix, whose own dynamics leave the folded pair ~2.8 dB "
                      "below the 5.1 mix); 1 = none; read once")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// blur-nx (2026-11-13, #62 of Blur's docs/cpu-near-exact-50-1113.md; exact): conversion.h's
// front_2_of_6_BE_to_interleaved_2_LE for a frame whose channels 2-5 are silent (the Switch pump).
REXCVAR_DEFINE_BOOL(audio_stereo_direct, true, "Audio",
                    "A frame whose channels 2-5 are all zero (found by audio_stereo_frame_gain's scan) is converted "
                    "from its front pair alone: the same samples. false: the full fold")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// nfsmw-nx (2026-12-04, grafted from the 287's rexglue-sdk-sw8 src/audio/downmix.cpp, build 213 of 2026-10-03): the
// 5.1 -> stereo weights as keys. NFSMW mixes in 5.1 and its player car's engine, with the camera behind, lands almost
// whole in the center channel: at the fold's -3 dB center it sat 4-5 dB below the Xbox 360 recording against the rest
// (Ironwood, the same stretch); at 0 dB the engine against the side channels went from 2-3 dB to 5.1 dB (360: 6.4 dB).
// The 287's toml keys (audio_pliegue_*) keep working; SetStereoFold, which nothing in this port calls, still wins.
REXCVAR_DEFINE_DOUBLE(audio_pliegue_central, 1.0, "Audio",
                      "Peso del canal central al pasar el 5.1 del juego a estereo (1 = 0 dB, desde la build 213; "
                      "0.7071 = -3 dB, el de antes)");
REXCVAR_DEFINE_DOUBLE(audio_pliegue_trasero, 0.70710678, "Audio",
                      "Peso de los canales traseros al pasar el 5.1 del juego a estereo");
REXCVAR_DEFINE_DOUBLE(audio_pliegue_lfe, 0.0, "Audio",
                      "Peso del canal LFE al pasar el 5.1 del juego a estereo (0 = fuera)");
REXCVAR_DEFINE_DOUBLE(audio_pliegue_escala, 0.58578644, "Audio",
                      "Ganancia total del plegado a estereo (0.5858 = 1/(1+0.7071), la de siempre)");

namespace rex::audio {
namespace {

// One output device exists, so the mix parameters are process state. The
// reader is the SDL device callback, which runs every 5.33 ms, so a plain
// mutex costs nothing and avoids a torn read across the four weights.
std::mutex g_mutex;
StereoFold g_fold = {};
bool g_fold_set = false;  // nfsmw-nx: SetStereoFold called (else the audio_pliegue_* keys)
SurroundMix g_mix = {};
float g_gain = 1.0f;

}  // namespace

void SetStereoFold(const StereoFold& fold) {
  std::lock_guard<std::mutex> lock(g_mutex);
  g_fold = fold;
  g_fold_set = true;
}

StereoFold GetStereoFold() {
  std::lock_guard<std::mutex> lock(g_mutex);
  if (g_fold_set)
    return g_fold;
  StereoFold fold;
  fold.center = float(REXCVAR_GET(audio_pliegue_central));
  fold.surround = float(REXCVAR_GET(audio_pliegue_trasero));
  fold.lfe = float(REXCVAR_GET(audio_pliegue_lfe));
  fold.scale = float(REXCVAR_GET(audio_pliegue_escala));
  return fold;
}

void SetSurroundMix(const SurroundMix& mix) {
  std::lock_guard<std::mutex> lock(g_mutex);
  g_mix = mix;
}

SurroundMix GetSurroundMix() {
  std::lock_guard<std::mutex> lock(g_mutex);
  return g_mix;
}

void SetOutputGain(float linear) {
  std::lock_guard<std::mutex> lock(g_mutex);
  g_gain = linear;
}

float GetOutputGain() {
  std::lock_guard<std::mutex> lock(g_mutex);
  return g_gain;
}

// blur-nx (2026-11-13, #62): rest_silent (optional) set when channels 2-5 are all +-0, found by the scan this already
// makes (only with audio_stereo_frame_gain other than 1: Blur's); the caller may then take the front pair alone.
float StereoFrameGain(const float* frame_be, size_t ch_samples, bool* rest_silent) {
  static const float gain = float(REXCVAR_GET(audio_stereo_frame_gain));
  if (rest_silent) {
    *rest_silent = false;
  }
  if (gain == 1.0f) {
    return 1.0f;
  }
  const auto* words = reinterpret_cast<const uint32_t*>(frame_be + 2 * ch_samples);
  uint32_t any = 0;
  for (size_t i = 0; i < 4 * ch_samples; ++i) {
    any |= words[i];
  }
  // (big-endian floats read as host words: the sign of +-0 is bit 7)
  if (rest_silent) {
    static const bool direct = REXCVAR_GET(audio_stereo_direct);
    *rest_silent = direct && !(any & 0xFFFFFF7Fu);
  }
  return (any & 0xFFFFFF7Fu) ? 1.0f : gain;
}

}  // namespace rex::audio
