/**
 * culdcept-nx (2026-11-20): xmo_opus.h.
 */
#include "xmo_opus.h"

#include <mutex>

#include <rex/logging.h>
#include <rex/platform.h>

#if defined(REX_OPUS_LINKED)  // port 597: the Switch with switch-libopus (REX_SWITCH_OPUS, the default)
#include <opus.h>
#else
#include <rex/platform/dynlib.h>
#endif

namespace rex::audio::xmo_opus {

#if defined(REX_OPUS_LINKED)  // port 597

struct Decoder {
  OpusDecoder* d;
};

Decoder* Create(int channels, int rate) {
  int error = 0;
  OpusDecoder* d = opus_decoder_create(rate, channels, &error);
  if (!d) {
    REXAPU_ERROR("[xmo] opus_decoder_create failed: {}", error);
    return nullptr;
  }
  return new Decoder{d};
}

void Destroy(Decoder* decoder) {
  if (!decoder) return;
  opus_decoder_destroy(decoder->d);
  delete decoder;
}

void Reset(Decoder* decoder) { opus_decoder_ctl(decoder->d, OPUS_RESET_STATE); }

int Decode(Decoder* decoder, const uint8_t* packet, int size, float* pcm, int max_samples) {
  return opus_decode_float(decoder->d, packet, size, pcm, max_samples, 0);
}

#else  // a PC: libopus loaded on first use

namespace {
constexpr int kOpusResetState = 4028;  // OPUS_RESET_STATE (opus_defines.h)
struct Api {
  void* (*create)(int32_t, int, int*) = nullptr;
  void (*destroy)(void*) = nullptr;
  int (*ctl)(void*, int, ...) = nullptr;
  int (*decode_float)(void*, const unsigned char*, int32_t, float*, int, int) = nullptr;
  rex::platform::DynamicLibrary lib;
  bool ok = false;
};

const Api& GetApi() {
  static Api api;
  static std::once_flag once;
  std::call_once(once, [] {
#if REX_PLATFORM_WIN32
    const char* names[] = {"libopus-0.dll", "opus.dll"};
#elif REX_PLATFORM_MAC
    const char* names[] = {"libopus.0.dylib", "libopus.dylib"};
#else
    const char* names[] = {"libopus.so.0", "libopus.so"};
#endif
    for (const char* name : names) {
      if (api.lib.Load(name)) break;
    }
    if (api.lib) {
      api.create = api.lib.GetSymbol<decltype(api.create)>("opus_decoder_create");
      api.destroy = api.lib.GetSymbol<decltype(api.destroy)>("opus_decoder_destroy");
      api.ctl = api.lib.GetSymbol<decltype(api.ctl)>("opus_decoder_ctl");
      api.decode_float = api.lib.GetSymbol<decltype(api.decode_float)>("opus_decode_float");
      api.ok = api.create && api.destroy && api.ctl && api.decode_float;
    }
    if (!api.ok)
      REXAPU_WARN("[xmo] libopus was not found ({}): the game's .xmo sounds are silent", names[0]);
  });
  return api;
}
}  // namespace

struct Decoder {
  void* d;
};

Decoder* Create(int channels, int rate) {
  const Api& api = GetApi();
  if (!api.ok) return nullptr;
  int error = 0;
  void* d = api.create(rate, channels, &error);
  if (!d) {
    REXAPU_ERROR("[xmo] opus_decoder_create failed: {}", error);
    return nullptr;
  }
  return new Decoder{d};
}

void Destroy(Decoder* decoder) {
  if (!decoder) return;
  GetApi().destroy(decoder->d);
  delete decoder;
}

void Reset(Decoder* decoder) { GetApi().ctl(decoder->d, kOpusResetState); }

int Decode(Decoder* decoder, const uint8_t* packet, int size, float* pcm, int max_samples) {
  return GetApi().decode_float(decoder->d, packet, size, pcm, max_samples, 0);
}

#endif

}  // namespace rex::audio::xmo_opus
