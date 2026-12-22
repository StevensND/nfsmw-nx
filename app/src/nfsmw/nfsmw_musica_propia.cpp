//nfsmw - your own music in EA Trax. The idea is XNFSMusicPlayer's, by xan1242 (none of its code is here).
//
// The player's songs (music.nfsmw or MP3 files in the music/ folder beside the NRO, or a MEGA folder) play through the
// SAME path as those of EA Trax: the game's music player (PathFinder) asks for them, the stream channel decodes them and
// the game gives them its music volume, the ducking, the filter, the pause and the fades.
//  1. At the start, a low priority thread decodes each MP3 with FFmpeg and turns it into an EA SCHl stream with EA-XA
//     (GSTR v3, SCDl blocks of 8,820 samples), the same format as the 3,257 streams of MW_Music.mus, in the guest's
//     memory (some 11 MB every 4 minutes).
//  2. When the game sends the event of an EA Trax song to be replaced (sub_825C5030, PATH_sendevent), it is left
//     pending; the stream track's next Play (sub_825C3408) is changed to "bank in memory" (a mode Play already has:
//     track+268 and +272) pointing at the player's song, with its length.
//  3. While it plays, and when it ends, PathFinder's next node (sub_825C9560) queues nothing: with the track empty the
//     game takes the song as finished, goes on to the next and shows its notice.
// Each time EA Trax asks for a song, nfsmw_musica_modo decides whether the game's plays or the player's next one (in
// alphabetical order, starting again at the end). The EA Trax notice shows its title, artist and album.
//
// Without the music/ folder (or without songs in it) no hook changes anything: each calls the original as it is.
// All these functions are also called directly: tools/llamadas_al_gancho.py gives those calls back to the hook.

#include "nfsmw_store_cards.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xmemory.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

extern "C" {
#include "libavcodec/avcodec.h"
}
#ifdef __SWITCH__
#include <switch.h>  // svcSleepThread, svcSetThreadCoreMask, svcGetThreadPriority (Preparar, CederTurno)
#endif

#include "nfsmw_audio_nativo.h"
#include "nfsmw_musica_azar.h"
#include "nfsmw_musica_mega.h"

REXCVAR_DEFINE_BOOL(nfsmw_musica_propia, true, "NFSMW",
                    "Canciones propias (music.nfsmw o MP3 en la carpeta music junto al NRO) por el reproductor de musica del juego. "
                    "Sin la carpeta no cambia nada");
REXCVAR_DEFINE_STRING(nfsmw_musica_modo, "mezclar", "NFSMW",
                      "Con canciones propias en la carpeta music: \"mezclar\" (una propia y una del juego, por turnos), "
                      "\"propias\" (solo las propias) o \"juego\" (solo las del juego)");
REXCVAR_DEFINE_BOOL(nfsmw_musica_azar, false, "NFSMW",
                    "The songs, the player's own and the game's, play in random order, none again until all have played. "
                    "false: alphabetical order by title. Changes from the next song");
REXCVAR_DEFINE_STRING(nfsmw_musica_mega, "", "NFSMW",
                      "Enlace de una carpeta de MEGA con canciones MP3 (https://mega.nz/folder/...#...): suenan bajadas de "
                      "internet en vez de las de la carpeta music, sin ocupar la SD. Vacio: las de la carpeta music");
REXCVAR_DEFINE_INT32(nfsmw_musica_cache_mb, 400, "NFSMW",
                     "Canciones de MEGA ya convertidas que se guardan en music/.cache para no volver a prepararlas "
                     "(unos 11 MB cada una; las mas antiguas se borran al pasar del tope). 0: ninguna");
REXCVAR_DEFINE_BOOL(nfsmw_musica_persecucion, true, "NFSMW",
                    "La policia corta EA Trax con la musica de persecucion del juego. false: siguen las canciones (como la "
                    "opcion «Musica interactiva» del juego, sin cambiarla en la partida)");
REXCVAR_DEFINE_BOOL(nfsmw_musica_sonda, false, "NFSMW",
                    "Solo medida: anota en el log los eventos, el Play de la pista de flujo, el nodo siguiente, el "
                    "callback de PathFinder y el aviso de cancion de EA Trax");

namespace nfsmw::hilos {
bool PrioridadHiloActual(int prioridad);
}

namespace {

using nfsmw::audio_nativo::Leer32;

// How often the thread that prepares the songs yields (see Preparar). Horizon does not share time among threads of
// the same priority on a core: without yielding, one that decodes for seconds leaves the others of its priority
// without a turn. Yielding without changing core (svcSleepThread(0)) gives the turn to those of its priority that
// wait on it; if there is none, it goes on at once.
constexpr int kCederCadaMs = 1;
void CederTurno() {
#ifdef __SWITCH__
  static thread_local auto ultimo = std::chrono::steady_clock::now();
  const auto ahora = std::chrono::steady_clock::now();
  if (ahora - ultimo >= std::chrono::milliseconds(kCederCadaMs)) {
    svcSleepThread(0);
    ultimo = std::chrono::steady_clock::now();
  }
#endif
}

constexpr uint32_t kProyectoPathFinder = 0x82A2D93C;  // [ ] = current project (tracks at +64 + 4 * index)
constexpr uint32_t kVectorEATrax = 0x82A311E8;        // std::vector<stSongInfo*>: +4 inicio, +8 fin
constexpr uint32_t kMuestrasBloque = 8820;            // 0.2 s at 44.1 kHz, like the SCDl of MW_Music.mus
constexpr int32_t kQuedaParaAcabarMs = 40;

std::atomic<uint32_t> g_lineas{0};
bool Sonda() {
  return REXCVAR_GET(nfsmw_musica_sonda) && g_lineas.fetch_add(1, std::memory_order_relaxed) < 4000;
}

// ---------------------------------------------------------------------------------------------------------------
// EA-XA v2 encoder (that of the Xbox 360's SCHl streams; reference decoder: vgmstream decode_ea_xa_v2). Frame of 28
// samples: 1 byte (filter << 4 | shift) and 14 bytes of nibbles (the first in the 4 high bits), or 0xEE + 2 history
// samples + 28 big-endian 16-bit PCM samples (61 bytes). The history carries on from one block to the next. Sample =
// clamp16(((nibble << 28) >> (shift + 8)) + h1 * c1 + h2 * c2 + 128) >> 8).
constexpr int kC1[4] = {0, 240, 460, 392};
constexpr int kC2[4] = {0, 0, -208, -220};

struct CanalXA {
  int h1 = 0, h2 = 0;
  bool primera = true;
};

int Recortar16(int64_t v) {
  return v < -32768 ? -32768 : v > 32767 ? 32767 : int(v);
}

void Poner16(std::vector<uint8_t>& out, int v) {
  out.push_back(uint8_t((v >> 8) & 0xFF));
  out.push_back(uint8_t(v & 0xFF));
}

void CodificarTrama(const int16_t* x, CanalXA& c, std::vector<uint8_t>& out) {
  if (c.primera) {
    c.primera = false;
    out.push_back(0xEE);
    Poner16(out, x[27]);
    Poner16(out, x[26]);
    for (int i = 0; i < 28; ++i) {
      Poner16(out, x[i]);
    }
    c.h1 = x[27];
    c.h2 = x[26];
    return;
  }
  int64_t mejor_error = INT64_MAX;
  int mejor_filtro = 0, mejor_desp = 0;
  int8_t mejores[28] = {};
  int mejor_h1 = c.h1, mejor_h2 = c.h2;
  for (int f = 0; f < 4; ++f) {
    for (int d = 0; d <= 12; ++d) {
      const int64_t paso = int64_t(1) << (20 - d);
      int h1 = c.h1, h2 = c.h2;
      int64_t error = 0;
      int8_t nib[28];
      for (int i = 0; i < 28 && error < mejor_error; ++i) {
        const int64_t prediccion = int64_t(h1) * kC1[f] + int64_t(h2) * kC2[f];
        const int64_t objetivo = int64_t(x[i]) * 256 - prediccion - 128;
        int64_t n = objetivo >= 0 ? (objetivo + paso / 2) / paso : -((-objetivo + paso / 2) / paso);
        n = std::clamp<int64_t>(n, -8, 7);
        const int s = Recortar16((n * paso + prediccion + 128) >> 8);
        const int64_t e = int64_t(s) - x[i];
        error += e * e;
        nib[i] = int8_t(n);
        h2 = h1;
        h1 = s;
      }
      if (error < mejor_error) {
        mejor_error = error;
        mejor_filtro = f;
        mejor_desp = d;
        std::memcpy(mejores, nib, sizeof(nib));
        mejor_h1 = h1;
        mejor_h2 = h2;
      }
    }
  }
  out.push_back(uint8_t((mejor_filtro << 4) | mejor_desp));
  for (int i = 0; i < 28; i += 2) {
    out.push_back(uint8_t(((mejores[i] & 0xF) << 4) | (mejores[i + 1] & 0xF)));
  }
  c.h1 = mejor_h1;
  c.h2 = mejor_h2;
}

void PonerEtiqueta(std::vector<uint8_t>& out, const char* etiqueta, uint32_t tam_pos_placeholder = 0) {
  (void)tam_pos_placeholder;
  out.insert(out.end(), etiqueta, etiqueta + 4);
}

void PonerLE32(std::vector<uint8_t>& out, uint32_t v) {
  for (int i = 0; i < 4; ++i) out.push_back(uint8_t(v >> (8 * i)));
}

void PonerBE32(std::vector<uint8_t>& out, uint32_t v) {
  for (int i = 3; i >= 0; --i) out.push_back(uint8_t(v >> (8 * i)));
}

void EscribirLE32(std::vector<uint8_t>& out, size_t pos, uint32_t v) {
  for (int i = 0; i < 4; ++i) out[pos + i] = uint8_t(v >> (8 * i));
}

void EscribirBE32(std::vector<uint8_t>& out, size_t pos, uint32_t v) {
  for (int i = 0; i < 4; ++i) out[pos + i] = uint8_t(v >> (8 * (3 - i)));
}

// A stereo EA SCHl stream being built: GSTR v3 header (that of stream 0 of MW_Music.mus with other samples, channels
// and rate), SCCl with the number of blocks, an SCDl every 8,820 samples and SCEl at the end.
class FlujoEA {
 public:
  explicit FlujoEA(int hz) : hz_(hz) {
    const size_t inicio = out_.size();
    PonerEtiqueta(out_, "SCHl");
    PonerLE32(out_, 0);  // size, at the end of the header
    PonerEtiqueta(out_, "GSTR");
    const uint8_t gstr[] = {0x01, 0x00, 0x00, 0x00, 0x06, 0x01, 0x65, 0xFD, 0x80, 0x01, 0x03, 0x85, 0x04};
    out_.insert(out_.end(), gstr, gstr + sizeof(gstr));
    pos_muestras_ = out_.size();
    PonerBE32(out_, 0);
    const uint8_t resto[] = {0x82, 0x01, 0x02, 0x84, 0x03, uint8_t(hz >> 16), uint8_t(hz >> 8), uint8_t(hz), 0xFF};
    out_.insert(out_.end(), resto, resto + sizeof(resto));
    while ((out_.size() - inicio) % 4) out_.push_back(0);
    EscribirLE32(out_, inicio + 4, uint32_t(out_.size() - inicio));
    PonerEtiqueta(out_, "SCCl");
    PonerLE32(out_, 12);
    pos_bloques_ = out_.size();
    PonerBE32(out_, 0);
  }

  void Anadir(int16_t izq, int16_t der) {
    pendientes_[0].push_back(izq);
    pendientes_[1].push_back(der);
    if (pendientes_[0].size() == kMuestrasBloque) {
      Bloque();
    }
  }

  std::vector<uint8_t> Terminar() {
    if (!pendientes_[0].empty()) {
      Bloque();
    }
    PonerEtiqueta(out_, "SCEl");
    PonerLE32(out_, 8);
    EscribirBE32(out_, pos_muestras_, muestras_);
    EscribirBE32(out_, pos_bloques_, bloques_);
    return std::move(out_);
  }

  uint32_t muestras() const { return muestras_; }

 private:
  void Bloque() {
    const uint32_t n = uint32_t(pendientes_[0].size());
    std::vector<uint8_t> datos[2];
    for (int c = 0; c < 2; ++c) {
      auto& p = pendientes_[c];
      while (p.size() % 28) p.push_back(p.empty() ? 0 : p.back());
      for (size_t i = 0; i < p.size(); i += 28) {
        CederTurno();  // the conversion to EA-XA is the longest part of preparing a song
        CodificarTrama(p.data() + i, canales_[c], datos[c]);
      }
      p.clear();
    }
    const size_t inicio = out_.size();
    PonerEtiqueta(out_, "SCDl");
    PonerLE32(out_, 0);
    PonerBE32(out_, n);
    PonerBE32(out_, 0);
    PonerBE32(out_, uint32_t(datos[0].size()));
    out_.insert(out_.end(), datos[0].begin(), datos[0].end());
    out_.insert(out_.end(), datos[1].begin(), datos[1].end());
    while ((out_.size() - inicio) % 4) out_.push_back(0);
    EscribirLE32(out_, inicio + 4, uint32_t(out_.size() - inicio));
    muestras_ += n;
    ++bloques_;
  }

  int hz_;
  std::vector<uint8_t> out_;
  std::vector<int16_t> pendientes_[2];
  CanalXA canales_[2];
  size_t pos_muestras_ = 0, pos_bloques_ = 0;
  uint32_t muestras_ = 0, bloques_ = 0;
};

// ---------------------------------------------------------------------------------------------------------------
// MP3 -> EA stream, with FFmpeg's MP3 decoder and its parser (the SDK has no libavformat).

/*
 * THE SAME LEVEL FOR ALL THE PLAYER'S SONGS. Each MP3 is mastered in its own way: through the game's same volume
 * chain some sounded far louder than others. When a song is prepared its loudness is measured (RMS of 400 ms blocks,
 * without those below -50 dBFS: silences do not lower the mean) and it gets a fixed gain to take it to this target,
 * that of a 2005 rock master like those of EA Trax. Fixed for the whole song: it changes neither its dynamics nor
 * the game's fades, pauses and dips. It never goes over -0.2 dBFS of peak (no clipping).
 */
REXCVAR_DEFINE_DOUBLE(nfsmw_musica_propia_objetivo_db, -12.0, "NFSMW",
                      "Musica propia (build 226): sonoridad a la que se lleva cada MP3 al prepararlo, en dBFS RMS "
                      "(bloques de 400 ms sin silencios). 0 = sin igualar, cada MP3 con su nivel");

int16_t AEntero(float v) {
  const float s = v * 32767.0f;
  return int16_t(s < -32768.0f ? -32768 : s > 32767.0f ? 32767 : int(s >= 0 ? s + 0.5f : s - 0.5f));
}

// What MP3 and Opus share: measures, levels and encodes the PCM (left and right interleaved) to an EA stream.
bool PcmAFlujo(std::vector<int16_t>& pcm, int hz, std::vector<uint8_t>& flujo, uint32_t& muestras, std::string& error,
               double& sonoridad_db, double& ganancia_db) {
  std::unique_ptr<FlujoEA> salida;
  // Loudness and peak; a fixed gain towards nfsmw_musica_propia_objetivo_db (see the cvar).
  const size_t por_bloque = std::max<size_t>(size_t(hz) * 2 * 2 / 5, 2);  // 400 ms, both channels
  double suma_bloques = 0.0;
  size_t bloques = 0;
  int pico = 0;
  for (size_t i = 0; i < pcm.size(); i += por_bloque) {
    CederTurno();
    const size_t fin_bloque = std::min(pcm.size(), i + por_bloque);
    double cuadrados = 0.0;
    for (size_t k = i; k < fin_bloque; ++k) {
      const int v = pcm[k];
      cuadrados += double(v) * double(v);
      pico = std::max(pico, v < 0 ? -v : v);
    }
    const double medio = cuadrados / double(fin_bloque - i) / (32768.0 * 32768.0);
    if (medio > 1e-5) {  // -50 dBFS
      suma_bloques += medio * double(fin_bloque - i);  // by samples, not by block
      bloques += fin_bloque - i;
    }
  }
  const double objetivo = REXCVAR_GET(nfsmw_musica_propia_objetivo_db);
  double ganancia = 1.0;
  if (bloques) {
    sonoridad_db = 10.0 * std::log10(suma_bloques / double(bloques));  // bloques: muestras admitidas
    if (objetivo != 0.0) {
      ganancia_db = std::clamp(objetivo - sonoridad_db, -12.0, 6.0);
      ganancia = std::pow(10.0, ganancia_db / 20.0);
      const double techo = 32768.0 * std::pow(10.0, -0.2 / 20.0);
      if (pico > 0 && double(pico) * ganancia > techo) {  // no clipping: the peak wins
        ganancia = techo / double(pico);
        ganancia_db = 20.0 * std::log10(ganancia);
      }
    }
  }
  salida = std::make_unique<FlujoEA>(hz);
  for (size_t i = 0; i + 1 < pcm.size(); i += 2) {
    if (ganancia == 1.0) {
      salida->Anadir(pcm[i], pcm[i + 1]);
    } else {
      const auto escalar = [ganancia](int16_t v) {
        const double s = std::round(double(v) * ganancia);
        return int16_t(std::clamp(s, -32768.0, 32767.0));
      };
      salida->Anadir(escalar(pcm[i]), escalar(pcm[i + 1]));
    }
  }
  std::vector<int16_t>().swap(pcm);
  if (salida->muestras() == 0) {
    error = "no salio audio";
    return false;
  }
  muestras = salida->muestras();
  flujo = salida->Terminar();
  return true;
}

// The MP3 already in memory (from the SD card or downloaded from MEGA).
bool DescodificarMp3Datos(std::vector<uint8_t> datos, std::vector<uint8_t>& flujo, uint32_t& muestras, int& hz,
                          std::string& error, double& sonoridad_db, double& ganancia_db) {
  sonoridad_db = 0.0;
  ganancia_db = 0.0;
  size_t pos = 0;
  // ID3v2 tag: a 10-byte header, size in 4 bytes of 7 bits, and 10 more if it has a footer.
  if (datos.size() > 10 && std::memcmp(datos.data(), "ID3", 3) == 0) {
    pos = 10 + ((size_t(datos[6] & 0x7F) << 21) | (size_t(datos[7] & 0x7F) << 14) | (size_t(datos[8] & 0x7F) << 7) |
                size_t(datos[9] & 0x7F));
    if (datos[5] & 0x10) pos += 10;
  }
  if (pos >= datos.size()) {
    error = "fichero vacio";
    return false;
  }
  datos.resize(datos.size() + AV_INPUT_BUFFER_PADDING_SIZE, 0);
  const size_t fin = datos.size() - AV_INPUT_BUFFER_PADDING_SIZE;

  const AVCodec* codec = avcodec_find_decoder(AV_CODEC_ID_MP3);
  AVCodecParserContext* analizador = av_parser_init(AV_CODEC_ID_MP3);
  AVCodecContext* ctx = codec ? avcodec_alloc_context3(codec) : nullptr;
  AVPacket* paquete = av_packet_alloc();
  AVFrame* trama = av_frame_alloc();
  std::vector<int16_t> pcm;  // left and right interleaved, to measure before encoding
  bool sin_memoria = false;
  bool demasiado_larga = false;
  bool bien = codec && analizador && ctx && paquete && trama && avcodec_open2(ctx, codec, nullptr) >= 0;
  if (!bien) error = "FFmpeg sin descodificador MP3";

  auto recibir = [&]() {
    while (avcodec_receive_frame(ctx, trama) == 0) {
      CederTurno();
      const int canales = trama->channels;
      if (!hz) {
        hz = trama->sample_rate;
      }
      const int n = trama->nb_samples;
      const auto formato = AVSampleFormat(trama->format);
      for (int i = 0; i < n; ++i) {
        int16_t l = 0, r = 0;
        const int c2 = canales > 1 ? 1 : 0;
        switch (formato) {
          case AV_SAMPLE_FMT_FLTP:
            l = AEntero(reinterpret_cast<const float*>(trama->extended_data[0])[i]);
            r = AEntero(reinterpret_cast<const float*>(trama->extended_data[c2])[i]);
            break;
          case AV_SAMPLE_FMT_FLT:
            l = AEntero(reinterpret_cast<const float*>(trama->data[0])[i * canales]);
            r = AEntero(reinterpret_cast<const float*>(trama->data[0])[i * canales + c2]);
            break;
          case AV_SAMPLE_FMT_S16P:
            l = reinterpret_cast<const int16_t*>(trama->extended_data[0])[i];
            r = reinterpret_cast<const int16_t*>(trama->extended_data[c2])[i];
            break;
          case AV_SAMPLE_FMT_S16:
            l = reinterpret_cast<const int16_t*>(trama->data[0])[i * canales];
            r = reinterpret_cast<const int16_t*>(trama->data[0])[i * canales + c2];
            break;
          default:
            break;
        }
        // At most 7 minutes of PCM (some 74 MB at 44.1 kHz); a longer song is not used.
        if (!sin_memoria && pcm.size() >= size_t(hz) * 2 * 60 * 7) {
          sin_memoria = true;
          demasiado_larga = true;
        }
        if (!sin_memoria) {
          try {
            pcm.push_back(l);
            pcm.push_back(r);
          } catch (const std::bad_alloc&) {
            sin_memoria = true;
          }
        }
      }
    }
  };

  while (bien && pos < fin) {
    CederTurno();
    uint8_t* trozo = nullptr;
    int tam = 0;
    const int usados = av_parser_parse2(analizador, ctx, &trozo, &tam, datos.data() + pos, int(fin - pos),
                                        AV_NOPTS_VALUE, AV_NOPTS_VALUE, 0);
    if (usados < 0) break;
    pos += size_t(usados);
    if (tam > 0) {
      paquete->data = trozo;
      paquete->size = tam;
      if (avcodec_send_packet(ctx, paquete) == 0) recibir();
    }
    if (usados == 0 && tam == 0) break;
  }
  if (bien) {
    uint8_t* trozo = nullptr;
    int tam = 0;
    av_parser_parse2(analizador, ctx, &trozo, &tam, nullptr, 0, AV_NOPTS_VALUE, AV_NOPTS_VALUE, 0);
    if (tam > 0) {
      paquete->data = trozo;
      paquete->size = tam;
      if (avcodec_send_packet(ctx, paquete) == 0) recibir();
    }
    avcodec_send_packet(ctx, nullptr);
    recibir();
  }
  av_frame_free(&trama);
  av_packet_free(&paquete);
  if (ctx) avcodec_free_context(&ctx);
  if (analizador) av_parser_close(analizador);
  if (!bien) return false;
  if (sin_memoria) {
    error = demasiado_larga ? "dura mas de 7 minutos" : "sin memoria para descodificarlo";
    return false;
  }
  if (pcm.empty() || hz <= 0) {
    error = "no salio audio";
    return false;
  }
  return PcmAFlujo(pcm, hz, flujo, muestras, error, sonoridad_db, ganancia_db);
}

bool DescodificarMp3(const std::filesystem::path& ruta, std::vector<uint8_t>& flujo, uint32_t& muestras, int& hz,
                     std::string& error, double& sonoridad_db, double& ganancia_db) {
  std::ifstream f(ruta, std::ios::binary);
  if (!f) {
    error = "no se puede abrir";
    return false;
  }
  std::vector<uint8_t> datos((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  return DescodificarMp3Datos(std::move(datos), flujo, muestras, hz, error, sonoridad_db, ganancia_db);
}

//---------------------------------------------------------------------------------------------------------------
// music.nfsmw, a single file with the list and the audio in Opus, so the SD card does not need an MP3 a song (made by
// tools/music/create_music_nfsmw.py). All little endian:
//   "NFSMUS01", u32 songs; for each song: title, artist and album (u16 of bytes and UTF-8), u64 position, u64 bytes,
//   u32 samples to skip at the beginning and u32 samples left after them (per channel, at 48 kHz).
//   Each song's audio: stereo Opus packets, each with its u16 of bytes before it.
struct EntradaPaquete {
  std::string titulo, artista, album;
  uint64_t posicion = 0, bytes = 0;
  uint32_t saltar = 0, total = 0;
};

constexpr int kHzOpus = 48000;

bool LeerIndicePaquete(std::ifstream& f, uint64_t tam_fichero, std::vector<EntradaPaquete>& out) {
  const auto u16 = [&f]() {
    uint8_t b[2] = {};
    f.read(reinterpret_cast<char*>(b), 2);
    return uint32_t(b[0]) | uint32_t(b[1]) << 8;
  };
  const auto u32 = [&]() {
    const uint32_t bajo = u16();
    return bajo | u16() << 16;
  };
  const auto u64 = [&]() {
    const uint64_t bajo = u32();
    return bajo | uint64_t(u32()) << 32;
  };
  const auto texto = [&]() {
    std::string s(u16(), '\0');
    f.read(s.data(), std::streamsize(s.size()));
    return s;
  };
  char firma[8] = {};
  f.read(firma, 8);
  if (!f || std::memcmp(firma, "NFSMUS01", 8) != 0) return false;
  const uint32_t canciones = u32();
  if (!f || canciones > 4096) return false;
  for (uint32_t i = 0; i < canciones; ++i) {
    EntradaPaquete e;
    e.titulo = texto();
    e.artista = texto();
    e.album = texto();
    e.posicion = u64();
    e.bytes = u64();
    e.saltar = u32();
    e.total = u32();
    if (!f || e.posicion > tam_fichero || e.bytes > tam_fichero - e.posicion) return false;
    out.push_back(std::move(e));
  }
  return true;
}

bool DescodificarOpus(const std::vector<uint8_t>& datos, const EntradaPaquete& e, std::vector<uint8_t>& flujo,
                      uint32_t& muestras, std::string& error, double& sonoridad_db, double& ganancia_db) {
  sonoridad_db = 0.0;
  ganancia_db = 0.0;
  if (e.total > uint64_t(kHzOpus) * 60 * 7) {
    error = "dura mas de 7 minutos";
    return false;
  }
  const AVCodec* codec = avcodec_find_decoder(AV_CODEC_ID_OPUS);
  AVCodecContext* ctx = codec ? avcodec_alloc_context3(codec) : nullptr;
  AVPacket* paquete = av_packet_alloc();
  AVFrame* trama = av_frame_alloc();
  // The allocations below can throw bad_alloc, and FFmpeg is freed all the same.
  struct Liberar {
    AVCodecContext*& ctx;
    AVPacket*& paquete;
    AVFrame*& trama;
    ~Liberar() {
      av_frame_free(&trama);
      av_packet_free(&paquete);
      if (ctx) avcodec_free_context(&ctx);  // libera tambien extradata
    }
  } liberar{ctx, paquete, trama};
  bool bien = ctx && paquete && trama;
  if (bien) {
    // OpusHead header: stereo, without a channel map and without samples to skip: the caller skips them (e.saltar).
    ctx->extradata = static_cast<uint8_t*>(av_mallocz(19 + AV_INPUT_BUFFER_PADDING_SIZE));
    bien = ctx->extradata != nullptr;
  }
  if (bien) {
    const uint8_t cabecera[19] = {'O', 'p', 'u', 's', 'H', 'e', 'a', 'd', 1, 2, 0, 0, 0x80, 0xBB, 0, 0, 0, 0, 0};
    std::memcpy(ctx->extradata, cabecera, sizeof(cabecera));
    ctx->extradata_size = sizeof(cabecera);
    bien = avcodec_open2(ctx, codec, nullptr) >= 0;
  }
  if (!bien) error = "FFmpeg sin descodificador de Opus";
  std::vector<int16_t> pcm;
  uint64_t por_saltar = e.saltar;
  // A damaged song is rejected whole, not left half way.
  bool mal_audio = false;
  const auto recibir = [&]() {
    for (;;) {
      CederTurno();
      const int r = avcodec_receive_frame(ctx, trama);
      if (r == AVERROR(EAGAIN) || r == AVERROR_EOF) return;
      if (r < 0 || AVSampleFormat(trama->format) != AV_SAMPLE_FMT_FLTP || trama->channels < 1) {
        mal_audio = true;
        return;
      }
      const float* izq = reinterpret_cast<const float*>(trama->extended_data[0]);
      const float* der = reinterpret_cast<const float*>(trama->extended_data[trama->channels > 1 ? 1 : 0]);
      for (int i = 0; i < trama->nb_samples; ++i) {
        if (por_saltar) {
          --por_saltar;
          continue;
        }
        if (pcm.size() >= size_t(e.total) * 2) break;
        pcm.push_back(AEntero(izq[i]));
        pcm.push_back(AEntero(der[i]));
      }
    }
  };
  std::vector<uint8_t> copia;
  size_t pos = 0;
  while (bien && !mal_audio && pos + 2 <= datos.size()) {
    const size_t tam = size_t(datos[pos]) | size_t(datos[pos + 1]) << 8;
    pos += 2;
    if (tam == 0 || tam > datos.size() - pos) {
      error = "paquete de audio danado";
      bien = false;
      break;
    }
    // FFmpeg asks for zero padding after each packet.
    copia.assign(datos.begin() + std::ptrdiff_t(pos), datos.begin() + std::ptrdiff_t(pos + tam));
    copia.resize(tam + AV_INPUT_BUFFER_PADDING_SIZE, 0);
    paquete->data = copia.data();
    paquete->size = int(tam);
    if (avcodec_send_packet(ctx, paquete) < 0) {
      mal_audio = true;
    } else {
      recibir();
    }
    pos += tam;
  }
  if (bien && !mal_audio && pos != datos.size()) mal_audio = true;
  if (bien && !mal_audio) {
    avcodec_send_packet(ctx, nullptr);
    recibir();
  }
  if (!bien) return false;
  if (mal_audio || pcm.empty() || pcm.size() < size_t(e.total) * 2) {
    error = "audio danado o incompleto";
    return false;
  }
  return PcmAFlujo(pcm, kHzOpus, flujo, muestras, error, sonoridad_db, ganancia_db);
}

// ---------------------------------------------------------------------------------------------------------------
// Prepared songs and playback state.

struct Cancion {
  std::string nombre;
  uint32_t direccion = 0;  // EA stream in the guest's memory
  uint32_t bytes = 0;
  uint32_t ms = 0;
  // Texts of the EA Trax notice (Latin-1 strings in the guest's memory; the game keeps the pointers).
  std::string titulo, artista, album;
  uint32_t dir_titulo = 0, dir_artista = 0, dir_album = 0;
  // Prepared by the background thread and not yet uploaded to the guest's memory (a game thread does that).
  std::shared_ptr<std::vector<uint8_t>> flujo;
  int hz = 0;
  uint32_t muestras = 0;
  double segundos_preparar = 0;
  double sonoridad_db = 0, ganancia_db = 0;  // measurement and fixed gain applied
  // Its position in the catalogue, where it comes from and its state in the window (see Ventana()).
  int indice = -1;
  int fuente = 0;  // kFuenteMp3, kFuentePaquete o kFuenteMega
  std::filesystem::path ruta;
  EntradaPaquete entrada;
  nfsmw::mega::Fichero mega;
  bool textos_ini = false;  // the texts come from canciones.ini: the MP3's tags do not change them
  bool preparando = false;  // the preparation thread is working on it (until Subir() places it)
  bool con_etiquetas = false;  // title and artist come from the MP3's tags
  bool quitada = false;        // no longer in the MEGA folder: not chosen again
  bool textos_nuevos = false;  // changed: Subir() puts them in the guest's memory
  bool fallida = false;     // could not be prepared or uploaded: not tried again
  int64_t fuera_desde_ms = 0;  // since when it is in memory without being in the window
};

constexpr int kFuenteMp3 = 0;
constexpr int kFuentePaquete = 1;
constexpr int kFuenteMega = 2;

// ---------------------------------------------------------------------------------------------------------------
// Title, artist and album: canciones.ini (if there is one) > ID3v2/ID3v1 tags > file name "Artist - Title". The
// game's font is 8-bit: it is converted to Latin-1, and what does not exist becomes "?".

std::string Latin1DeUtf8(const std::string& s) {
  std::string out;
  for (size_t i = 0; i < s.size();) {
    const uint8_t c = uint8_t(s[i]);
    uint32_t cp = c;
    size_t n = 1;
    if (c >= 0xF0) { cp = c & 0x07; n = 4; }
    else if (c >= 0xE0) { cp = c & 0x0F; n = 3; }
    else if (c >= 0xC0) { cp = c & 0x1F; n = 2; }
    for (size_t k = 1; k < n && i + k < s.size(); ++k) cp = (cp << 6) | (uint8_t(s[i + k]) & 0x3F);
    out.push_back(cp < 0x100 ? char(cp) : '?');
    i += n;
  }
  return out;
}

std::string Recortar(std::string s) {
  while (!s.empty() && (uint8_t(s.back()) <= ' ' || s.back() == '\0')) s.pop_back();
  size_t i = 0;
  while (i < s.size() && uint8_t(s[i]) <= ' ') ++i;
  return s.substr(i);
}

// Text of an ID3v2 frame (encoding byte + text): 0 Latin-1, 1 UTF-16 with BOM, 2 UTF-16BE, 3 UTF-8.
std::string TextoId3(const uint8_t* p, size_t n) {
  if (n < 1) return {};
  const uint8_t cod = p[0];
  ++p;
  --n;
  std::string out;
  if (cod == 0) {
    out.assign(reinterpret_cast<const char*>(p), n);
  } else if (cod == 3) {
    out = Latin1DeUtf8(std::string(reinterpret_cast<const char*>(p), n));
  } else {
    bool be = cod == 2;
    size_t i = 0;
    if (cod == 1 && n >= 2) {
      be = p[0] == 0xFE && p[1] == 0xFF;
      i = 2;
    }
    for (; i + 1 < n; i += 2) {
      const uint16_t u = be ? uint16_t((p[i] << 8) | p[i + 1]) : uint16_t((p[i + 1] << 8) | p[i]);
      if (!u) break;
      out.push_back(u < 0x100 ? char(u) : '?');
    }
  }
  const size_t cero = out.find('\0');
  return Recortar(cero == std::string::npos ? out : out.substr(0, cero));
}

void LeerEtiquetas(const std::vector<uint8_t>& d, std::string& titulo, std::string& artista, std::string& album) {
  if (d.size() > 10 && std::memcmp(d.data(), "ID3", 3) == 0) {
    const int version = d[3];
    const size_t fin = std::min(d.size(), 10 + ((size_t(d[6] & 0x7F) << 21) | (size_t(d[7] & 0x7F) << 14) |
                                                (size_t(d[8] & 0x7F) << 7) | size_t(d[9] & 0x7F)));
    size_t p = 10;
    if (d[5] & 0x40 && p + 4 <= fin) {  // cabecera extendida
      const size_t ext = (size_t(d[p]) << 24) | (size_t(d[p + 1]) << 16) | (size_t(d[p + 2]) << 8) | d[p + 3];
      p += version >= 4 ? ext : ext + 4;
    }
    while (p + 10 <= fin && d[p]) {
      const std::string id(reinterpret_cast<const char*>(&d[p]), 4);
      const size_t tam = version >= 4 ? ((size_t(d[p + 4] & 0x7F) << 21) | (size_t(d[p + 5] & 0x7F) << 14) |
                                         (size_t(d[p + 6] & 0x7F) << 7) | size_t(d[p + 7] & 0x7F))
                                      : ((size_t(d[p + 4]) << 24) | (size_t(d[p + 5]) << 16) |
                                         (size_t(d[p + 6]) << 8) | size_t(d[p + 7]));
      if (p + 10 + tam > fin) break;
      if (id == "TIT2" && titulo.empty()) titulo = TextoId3(&d[p + 10], tam);
      if (id == "TPE1" && artista.empty()) artista = TextoId3(&d[p + 10], tam);
      if (id == "TALB" && album.empty()) album = TextoId3(&d[p + 10], tam);
      p += 10 + tam;
    }
  }
  if (d.size() > 128 && std::memcmp(&d[d.size() - 128], "TAG", 3) == 0) {
    const char* t = reinterpret_cast<const char*>(&d[d.size() - 128]);
    if (titulo.empty()) titulo = Recortar(std::string(t + 3, 30));
    if (artista.empty()) artista = Recortar(std::string(t + 33, 30));
    if (album.empty()) album = Recortar(std::string(t + 63, 30));
  }
}

// canciones.ini: a section a file, [name.mp3], with titulo=, artista= and album= (UTF-8).
struct Ajustes {
  std::string titulo, artista, album;
};

std::vector<std::pair<std::string, Ajustes>> LeerCancionesIni(std::istream& f) {
  std::vector<std::pair<std::string, Ajustes>> out;
  std::string linea;
  while (std::getline(f, linea)) {
    if (!linea.empty() && linea.back() == '\r') linea.pop_back();
    if (linea.size() >= 3 && uint8_t(linea[0]) == 0xEF && uint8_t(linea[1]) == 0xBB && uint8_t(linea[2]) == 0xBF) {
      linea = linea.substr(3);
    }
    linea = Recortar(linea);
    if (linea.empty() || linea[0] == '#' || linea[0] == ';') continue;
    if (linea.front() == '[' && linea.back() == ']') {
      out.emplace_back(Recortar(linea.substr(1, linea.size() - 2)), Ajustes{});
      continue;
    }
    const size_t igual = linea.find('=');
    if (out.empty() || igual == std::string::npos) continue;
    std::string clave = Recortar(linea.substr(0, igual));
    std::transform(clave.begin(), clave.end(), clave.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    const std::string valor = Latin1DeUtf8(Recortar(linea.substr(igual + 1)));
    if (clave == "titulo" || clave == "title") out.back().second.titulo = valor;
    if (clave == "artista" || clave == "artist") out.back().second.artista = valor;
    if (clave == "album") out.back().second.album = valor;
  }
  return out;
}

std::vector<std::pair<std::string, Ajustes>> LeerCancionesIni(const std::filesystem::path& ruta) {
  std::ifstream f(ruta);
  return LeerCancionesIni(f);
}

uint32_t CadenaInvitado(rex::memory::Memory* memoria, const std::string& s) {
  const uint32_t dir = memoria->SystemHeapAlloc(uint32_t(s.size() + 1), 0x10);
  if (dir) {
    std::memcpy(memoria->TranslateVirtual(dir), s.c_str(), s.size() + 1);
    NFSMW_STORE_CARDS_HOST(memoria->TranslateVirtual(dir), s.size() + 1);
  }
  return dir;
}

std::mutex g_mutex;
// The catalogue, every song with its texts and where it comes from; only those of the window are in the guest's
// memory (direccion != 0).
std::vector<Cancion> g_canciones;
std::vector<Cancion> g_preparadas;  // from the background thread, waiting for Subir()
std::atomic<int> g_listas{0};       // songs of the catalogue
std::once_flag g_arranque;
std::thread g_hilo;  // persistent: on the Switch a detached thread closes the game

std::atomic<int> g_pendiente{-1};     // the player's song that replaces the next music Play
std::atomic<int> g_sonando{-1};       // the player's song on the stream track
std::atomic<uint32_t> g_pista_flujo{0};  // the stream track (Play r3) while the player's song plays
std::atomic<bool> g_fin_anotado{false};
std::atomic<bool> g_aviso_rapido{false};  // song changed with the controller: its notice without the 5 s wait
std::atomic<int> g_aviso{-1};  // the player's song whose title goes in the EA Trax notice (that of the last event)
std::atomic<bool> g_pasar_siguiente{false};  // the player's song ended: StartLicensedMusic from the state machine
std::atomic<bool> g_pedir_siguiente{false};  // the player (ZR + Right) or the first of the player's songs is ready
std::atomic<bool> g_avisada_primera{false};
// The Music tab asks for the MEGA folder to be read again (songs added with the game open); the preparation thread
// does it (RefrescarMega).
std::atomic<bool> g_pedir_refresco{false};
std::atomic<bool> g_sin_refresco{false};  // another folder was linked: the new one comes in when the game is opened again
// true from the moment the GAME asks for its first EA Trax song. Until then (the intro) nothing plays that could be
// changed: the player's first song is not forced and the player is not attended to.
std::atomic<bool> g_juego_pidio{false};
// "Previous" (ZR + Left): the songs that have started (the last one is playing) and the one to force at the next
// request: one of the player's (at the EA Trax event) or one of the game's (in the EA Trax list, sub_82203040).
struct Sonada {
  bool propia;
  int indice;
};
std::mutex g_mutex_historial;
std::vector<Sonada> g_historial;
std::atomic<bool> g_pedir_anterior{false};
std::atomic<int> g_forzar_tipo{-1};  // -1 nothing, 0 one of the game's, 1 one of the player's
std::atomic<int> g_forzar_indice{-1};
void Anotar(bool propia, int indice) {
  if (indice < 0) return;
  std::lock_guard<std::mutex> l(g_mutex_historial);
  if (!g_historial.empty() && g_historial.back().propia == propia && g_historial.back().indice == indice) return;
  g_historial.push_back({propia, indice});
  if (g_historial.size() > 64) g_historial.erase(g_historial.begin());
}

// The songs of music.nfsmw. They only go in the catalogue; the audio is prepared when they enter the window
// (PrepararCancion).
void CatalogoPaquete(const std::filesystem::path& ruta, std::vector<Cancion>& catalogo) {
  std::ifstream f(ruta, std::ios::binary);
  std::error_code ec;
  const uint64_t tam_fichero = std::filesystem::file_size(ruta, ec);
  std::vector<EntradaPaquete> entradas;
  bool indice = false;
  try {
    indice = f && !ec && LeerIndicePaquete(f, tam_fichero, entradas);
  } catch (const std::exception&) {
    indice = false;
  }
  if (!indice) {
    REXLOG_WARN("[musica] {}: no se puede leer", ruta.filename().string());
    return;
  }
  int numero = 0;
  for (const EntradaPaquete& e : entradas) {
    ++numero;
    Cancion c;
    c.nombre = e.titulo.empty() ? "Track " + std::to_string(numero) : e.titulo;
    c.fuente = kFuentePaquete;
    c.ruta = ruta;
    c.entrada = e;
    c.titulo = Latin1DeUtf8(c.nombre);
    c.artista = Latin1DeUtf8(e.artista);
    c.album = Latin1DeUtf8(e.album);
    catalogo.push_back(std::move(c));
  }
}

// The converted song, in music/.cache/<name>_<size>.nfsxa (preparing an MP3 takes some 25 s on the console). It is
// written the first time, from this thread (not the audio's), in pieces and yielding; afterwards it is loaded as it
// is. Header: "NFSXA001", samples, Hz, loudness and gain (double), bytes of the stream; then the stream.
constexpr char kFirmaCache[8] = {'N', 'F', 'S', 'X', 'A', '0', '0', '1'};

std::filesystem::path RutaCache(const std::filesystem::path& mp3) {
  std::error_code ec;
  const auto tam = std::filesystem::file_size(mp3, ec);
  // The target level goes in the name: the fixed gain is inside the stream.
  const int objetivo = int(std::lround(REXCVAR_GET(nfsmw_musica_propia_objetivo_db) * 10.0));
  return mp3.parent_path() / ".cache" /
         (mp3.stem().string() + "_" + std::to_string(ec ? 0 : tam) + "_" + std::to_string(objetivo) + ".nfsxa");
}

// The cache of a MEGA song, by its identifier and size, and the limit (nfsmw_musica_cache_mb): past it, the oldest
// are deleted.
std::filesystem::path RutaCacheMega(const std::string& handle, uint64_t bytes) {
  const int objetivo = int(std::lround(REXCVAR_GET(nfsmw_musica_propia_objetivo_db) * 10.0));
  return rex::filesystem::GetExecutableFolder() / "music" / ".cache" /
         ("mega_" + handle + "_" + std::to_string(bytes) + "_" + std::to_string(objetivo) + ".nfsxa");
}

void RecortarCacheMega() {
  const uint64_t tope = uint64_t(std::max(0, REXCVAR_GET(nfsmw_musica_cache_mb))) * 1024 * 1024;
  const auto carpeta = rex::filesystem::GetExecutableFolder() / "music" / ".cache";
  std::error_code ec;
  std::vector<std::pair<std::filesystem::file_time_type, std::filesystem::path>> ficheros;
  uint64_t total = 0;
  for (const auto& e : std::filesystem::directory_iterator(carpeta, ec)) {
    const std::string nombre = e.path().filename().string();
    if (nombre.rfind("mega_", 0) != 0 || e.path().extension() != ".nfsxa") continue;
    total += e.file_size(ec);
    ficheros.emplace_back(e.last_write_time(ec), e.path());
  }
  std::sort(ficheros.begin(), ficheros.end());
  for (const auto& [hora, ruta] : ficheros) {
    if (total <= tope) break;
    const uint64_t tam = std::filesystem::file_size(ruta, ec);
    if (std::filesystem::remove(ruta, ec)) {
      total -= std::min(total, tam);
      REXLOG_INFO("[musica] cache de MEGA: borrada {} (tope {} MB)", ruta.filename().string(),
                  REXCVAR_GET(nfsmw_musica_cache_mb));
    }
  }
}

bool LeerCache(const std::filesystem::path& ruta, std::vector<uint8_t>& flujo, uint32_t& muestras, int& hz,
               double& sonoridad_db, double& ganancia_db, Ajustes* textos = nullptr) {
  std::ifstream f(ruta, std::ios::binary);
  char firma[8];
  uint32_t bytes = 0;
  int32_t hz32 = 0;
  if (!f.read(firma, 8) || std::memcmp(firma, kFirmaCache, 8) != 0) return false;
  if (!f.read(reinterpret_cast<char*>(&muestras), 4) || !f.read(reinterpret_cast<char*>(&hz32), 4) ||
      !f.read(reinterpret_cast<char*>(&sonoridad_db), 8) || !f.read(reinterpret_cast<char*>(&ganancia_db), 8) ||
      !f.read(reinterpret_cast<char*>(&bytes), 4)) {
    return false;
  }
  if (hz32 <= 0 || bytes == 0 || bytes > 64u * 1024 * 1024) return false;
  flujo.resize(bytes);
  if (!f.read(reinterpret_cast<char*>(flujo.data()), std::streamsize(bytes))) return false;
  hz = hz32;
  // The notice's texts (title, artist and album; u16 of bytes and Latin-1), if there are any.
  if (textos) {
    for (std::string* t : {&textos->titulo, &textos->artista, &textos->album}) {
      uint16_t n = 0;
      if (!f.read(reinterpret_cast<char*>(&n), 2)) break;
      t->assign(n, '\0');
      if (!f.read(t->data(), n)) {
        t->clear();
        break;
      }
    }
  }
  return true;
}

void EscribirCache(const std::filesystem::path& ruta, const std::vector<uint8_t>& flujo, uint32_t muestras, int hz,
                   double sonoridad_db, double ganancia_db, const Ajustes* textos = nullptr) {
  std::error_code ec;
  std::filesystem::create_directories(ruta.parent_path(), ec);
  const auto temporal = ruta.string() + ".tmp";
  {
    std::ofstream f(temporal, std::ios::binary | std::ios::trunc);
    const int32_t hz32 = hz;
    const uint32_t bytes = uint32_t(flujo.size());
    f.write(kFirmaCache, 8);
    f.write(reinterpret_cast<const char*>(&muestras), 4);
    f.write(reinterpret_cast<const char*>(&hz32), 4);
    f.write(reinterpret_cast<const char*>(&sonoridad_db), 8);
    f.write(reinterpret_cast<const char*>(&ganancia_db), 8);
    f.write(reinterpret_cast<const char*>(&bytes), 4);
    for (size_t pos = 0; f && pos < flujo.size(); pos += 256 * 1024) {
      f.write(reinterpret_cast<const char*>(flujo.data() + pos), std::streamsize(std::min<size_t>(256 * 1024, flujo.size() - pos)));
      CederTurno();
    }
    if (textos) {
      for (const std::string* t : {&textos->titulo, &textos->artista, &textos->album}) {
        const uint16_t n = uint16_t(std::min<size_t>(t->size(), 1024));
        f.write(reinterpret_cast<const char*>(&n), 2);
        f.write(t->data(), n);
      }
    }
    if (!f) {
      f.close();
      std::filesystem::remove(temporal, ec);
      REXLOG_WARN("[musica] no se pudo guardar {} en la cache", ruta.filename().string());
      return;
    }
  }
  std::filesystem::rename(temporal, ruta, ec);
  if (ec) std::filesystem::remove(temporal, ec);
}

// Title, artist and album of an MP3 without reading it whole: the ID3v2 is at the beginning (the first megabyte is
// enough unless a huge cover comes before the texts) and the ID3v1 in the last 128 bytes.
void EtiquetasMp3(const std::filesystem::path& ruta, Cancion& c) {
  std::ifstream f(ruta, std::ios::binary);
  std::error_code ec;
  const uint64_t tam = std::filesystem::file_size(ruta, ec);
  if (!f || ec) return;
  std::vector<uint8_t> d(size_t(std::min<uint64_t>(tam, 1u << 20)));
  f.read(reinterpret_cast<char*>(d.data()), std::streamsize(d.size()));
  if (tam > d.size() && tam >= 128) {
    std::vector<uint8_t> cola(128);
    f.clear();
    f.seekg(std::streamoff(tam - 128));
    if (f.read(reinterpret_cast<char*>(cola.data()), 128)) d.insert(d.end(), cola.begin(), cola.end());
  }
  LeerEtiquetas(d, c.titulo, c.artista, c.album);
}

void CatalogoMp3(const std::filesystem::path& carpeta, std::vector<Cancion>& catalogo) {
  std::error_code ec;
  std::vector<std::filesystem::path> ficheros;
  for (const auto& e : std::filesystem::directory_iterator(carpeta, ec)) {
    std::string ext = e.path().extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    if (e.is_regular_file(ec) && ext == ".mp3") ficheros.push_back(e.path());
  }
  std::sort(ficheros.begin(), ficheros.end());
  const auto ini = LeerCancionesIni(carpeta / "canciones.ini");
  for (const auto& ruta : ficheros) {
    Cancion c;
    c.nombre = ruta.filename().string();
    c.fuente = kFuenteMp3;
    c.ruta = ruta;
    for (const auto& [fichero, a] : ini) {
      if (fichero == c.nombre) {
        c.titulo = a.titulo;
        c.artista = a.artista;
        c.album = a.album;
      }
    }
    EtiquetasMp3(ruta, c);
    if (c.titulo.empty()) {
      const std::string base_nombre = Latin1DeUtf8(ruta.stem().string());
      const size_t guion = base_nombre.find(" - ");
      if (guion != std::string::npos && c.artista.empty()) {
        c.artista = Recortar(base_nombre.substr(0, guion));
        c.titulo = Recortar(base_nombre.substr(guion + 3));
      } else {
        c.titulo = base_nombre;
      }
    }
    catalogo.push_back(std::move(c));
  }
}

// The MP3 files of the link's MEGA folder (and its subfolders), ordered by name. Title and artist from the name
// "Artist - Title.mp3"; once downloaded, its tags win.
bool CatalogoMega(const std::string& enlace, std::vector<Cancion>& catalogo) {
  std::vector<nfsmw::mega::Fichero> ficheros;
  std::vector<nfsmw::mega::Carpeta> carpetas;
  std::string error;
  const auto antes = std::chrono::steady_clock::now();
  bool bien = false;
  try {
    bien = nfsmw::mega::Listar(enlace, ficheros, carpetas, error);
  } catch (const std::exception& e) {
    error = e.what();
  }
  if (!bien) {
    REXLOG_WARN("[musica] MEGA: no se puede leer la carpeta ({})", error);
    return false;
  }
  std::sort(ficheros.begin(), ficheros.end(),
            [](const nfsmw::mega::Fichero& a, const nfsmw::mega::Fichero& b) { return a.nombre < b.nombre; });
  // For MP3 files without tags named "Title - Artist", a canciones.ini in the MEGA folder (the same format as the SD
  // card's) wins over everything else. It is downloaded only if it changed (in MEGA each version is another file).
  // Only the preparation thread uses it.
  static std::vector<std::pair<std::string, Ajustes>> ini;
  static std::string ini_handle;
  bool hay_ini = false;
  for (const auto& f : ficheros) {
    std::string nombre = f.nombre;
    std::transform(nombre.begin(), nombre.end(), nombre.begin(), [](unsigned char ch) { return char(std::tolower(ch)); });
    if (nombre != "canciones.ini" || f.bytes > 1024 * 1024) continue;
    hay_ini = true;
    if (f.handle == ini_handle) continue;
    std::vector<uint8_t> datos;
    std::string error_ini;
    if (nfsmw::mega::Bajar(enlace, f, datos, error_ini)) {
      std::istringstream texto(std::string(datos.begin(), datos.end()));
      ini = LeerCancionesIni(texto);
      ini_handle = f.handle;
      REXLOG_INFO("[musica] MEGA: canciones.ini con {} canciones", ini.size());
    } else {
      REXLOG_WARN("[musica] MEGA: no se puede bajar canciones.ini ({})", error_ini);
    }
  }
  if (!hay_ini) {
    ini.clear();
    ini_handle.clear();
  }
  for (const auto& f : ficheros) {
    std::string ext = f.nombre.size() > 4 ? f.nombre.substr(f.nombre.size() - 4) : std::string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    if (ext != ".mp3") continue;
    Cancion c;
    c.nombre = f.nombre;
    c.fuente = kFuenteMega;
    c.mega = f;
    const std::string base_nombre = Latin1DeUtf8(f.nombre.substr(0, f.nombre.size() - 4));
    const size_t guion = base_nombre.find(" - ");
    if (guion != std::string::npos) {
      c.artista = Recortar(base_nombre.substr(0, guion));
      c.titulo = Recortar(base_nombre.substr(guion + 3));
    } else {
      c.titulo = base_nombre;
    }
    for (const auto& [fichero, a] : ini) {
      if (fichero == f.nombre) {
        if (!a.titulo.empty()) c.titulo = a.titulo;
        if (!a.artista.empty()) c.artista = a.artista;
        c.album = a.album;
        c.textos_ini = true;
      }
    }
    catalogo.push_back(std::move(c));
  }
  REXLOG_INFO("[musica] MEGA: {} ficheros y {} carpetas en el enlace, {} MP3; leido en {:.1f} s", ficheros.size(),
              carpetas.size(), catalogo.size(),
              std::chrono::duration<double>(std::chrono::steady_clock::now() - antes).count());
  return true;
}

// The audio of a catalogue song, on the preparation thread: the EA stream from the cache or just converted.
bool PrepararCancion(Cancion& c) {
  const auto antes = std::chrono::steady_clock::now();
  std::vector<uint8_t> flujo;
  uint32_t muestras = 0;
  int hz = 0;
  std::string error;
  double sonoridad_db = 0.0, ganancia_db = 0.0;
  // An allocation that fails anywhere in the preparation only drops this song.
  bool descodificada = false;
  bool de_cache = false;
  try {
    const bool cache_mega = c.fuente == kFuenteMega && REXCVAR_GET(nfsmw_musica_cache_mb) > 0;
    if (cache_mega) {
      const auto cache = RutaCacheMega(c.mega.handle, c.mega.bytes);
      Ajustes textos;
      de_cache = LeerCache(cache, flujo, muestras, hz, sonoridad_db, ganancia_db, &textos);
      if (de_cache && !c.textos_ini && !textos.titulo.empty()) {
        c.con_etiquetas = true;
        c.titulo = textos.titulo;
        if (!textos.artista.empty()) c.artista = textos.artista;
        c.album = textos.album;
      }
      if (de_cache) {
        descodificada = true;
        std::error_code ec_hora;  // the most used is not the first to be deleted
        std::filesystem::last_write_time(cache, std::filesystem::file_time_type::clock::now(), ec_hora);
      }
    }
    if (c.fuente == kFuenteMega && de_cache) {
      // it is there already
    } else if (c.fuente == kFuenteMega) {
      std::vector<uint8_t> datos;
      const auto inicio_bajada = std::chrono::steady_clock::now();
      if (nfsmw::mega::Bajar(REXCVAR_GET(nfsmw_musica_mega), c.mega, datos, error)) {
        const double segundos = std::chrono::duration<double>(std::chrono::steady_clock::now() - inicio_bajada).count();
        REXLOG_INFO("[musica] MEGA: {} bajada ({:.1f} MB en {:.1f} s)", c.nombre, datos.size() / 1048576.0, segundos);
        Ajustes etiquetas;
        LeerEtiquetas(datos, etiquetas.titulo, etiquetas.artista, etiquetas.album);
        if (!c.textos_ini && !etiquetas.titulo.empty()) {
          c.con_etiquetas = true;
          c.titulo = etiquetas.titulo;
          if (!etiquetas.artista.empty()) c.artista = etiquetas.artista;
          c.album = etiquetas.album;
        }
        descodificada = DescodificarMp3Datos(std::move(datos), flujo, muestras, hz, error, sonoridad_db, ganancia_db);
        if (descodificada && cache_mega) {
          EscribirCache(RutaCacheMega(c.mega.handle, c.mega.bytes), flujo, muestras, hz, sonoridad_db, ganancia_db,
                        &etiquetas);
          RecortarCacheMega();
        }
      }
    } else if (c.fuente == kFuentePaquete) {
      std::ifstream f(c.ruta, std::ios::binary);
      std::vector<uint8_t> datos(static_cast<size_t>(c.entrada.bytes));
      f.seekg(std::streamoff(c.entrada.posicion));
      f.read(reinterpret_cast<char*>(datos.data()), std::streamsize(datos.size()));
      hz = kHzOpus;
      if (f) {
        descodificada = DescodificarOpus(datos, c.entrada, flujo, muestras, error, sonoridad_db, ganancia_db);
      } else {
        error = "no se puede leer su audio";
      }
    } else {
      const auto cache = RutaCache(c.ruta);
      de_cache = LeerCache(cache, flujo, muestras, hz, sonoridad_db, ganancia_db);
      descodificada = de_cache || DescodificarMp3(c.ruta, flujo, muestras, hz, error, sonoridad_db, ganancia_db);
      if (descodificada && !de_cache) EscribirCache(cache, flujo, muestras, hz, sonoridad_db, ganancia_db);
    }
  } catch (const std::exception& e) {
    error = std::string("sin memoria al prepararla (") + e.what() + ")";
    std::vector<uint8_t>().swap(flujo);
    descodificada = false;
  }
  if (de_cache) REXLOG_INFO("[musica] {}: de la cache", c.nombre);
  if (!descodificada || hz <= 0) {
    REXLOG_WARN("[musica] {}: no se puede usar ({})", c.nombre, error);
    return false;
  }
  c.bytes = uint32_t(flujo.size());
  c.hz = hz;
  c.muestras = muestras;
  c.sonoridad_db = sonoridad_db;
  c.ganancia_db = ganancia_db;
  c.flujo = std::make_shared<std::vector<uint8_t>>(std::move(flujo));
  c.ms = uint32_t(uint64_t(muestras) * 1000 / uint32_t(hz));
  c.segundos_preparar = std::chrono::duration<double>(std::chrono::steady_clock::now() - antes).count();
  return true;
}

bool Usable(const Cancion& c) { return !c.fallida && !c.quitada; }

// The order of the songs, the player's own and the game's: random, or alphabetical by the title the notice shows. With
// `mezclar` the alphabetical order is a single one for both. All of it with g_mutex held.
using nfsmw::musica::Puesto;
const uint32_t g_semilla = uint32_t(std::chrono::system_clock::now().time_since_epoch().count() ^
                                    (std::chrono::steady_clock::now().time_since_epoch().count() >> 3));
nfsmw::musica::ColaAzar g_cola_azar(g_semilla);
bool g_azar = false;  // the order in use; the menu's option changes it at the next song
Puesto g_ultima_propia, g_ultima_juego;  // the last one of each kind that started (indice -1: none)
bool g_ultima_es_juego = false;
std::vector<Puesto> g_alfabetico;    // the player's own, sorted
std::vector<std::string> g_titulos;  // the titles they were sorted by
size_t g_inicio = 0;

bool Mezcladas() {
  const std::string modo = REXCVAR_GET(nfsmw_musica_modo);
  return modo != "propias" && modo != "juego";
}

// Where the alphabetical order of the own songs or the game's goes on from (nullptr: from the start).
const Puesto* UltimaDe(bool juego) {
  const Puesto& u = (Mezcladas() ? g_ultima_es_juego : juego) ? g_ultima_juego : g_ultima_propia;
  return u.indice >= 0 ? &u : nullptr;
}

void AjustarOrden(int n) {
  const bool azar = REXCVAR_GET(nfsmw_musica_azar);
  if (azar && !g_azar) g_cola_azar.Reiniciar(g_ultima_propia.indice);
  g_azar = azar;
  if (azar) {
    g_cola_azar.Ajustar(n, [](int i) { return Usable(g_canciones[size_t(i)]); });
    return;
  }
  bool cambia = g_titulos.size() != size_t(n);
  g_titulos.resize(size_t(n));
  for (int i = 0; i < n; ++i) {
    const std::string& t = g_canciones[size_t(i)].titulo;
    if (g_titulos[size_t(i)] == t) continue;
    g_titulos[size_t(i)] = t;
    cambia = true;
  }
  if (cambia) {
    g_alfabetico.clear();
    for (int i = 0; i < n; ++i) g_alfabetico.push_back({nfsmw::musica::ClaveTitulo(g_titulos[size_t(i)]), false, i});
    std::sort(g_alfabetico.begin(), g_alfabetico.end());
  }
  const Puesto* ultima = UltimaDe(false);
  g_inicio = ultima ? size_t(std::upper_bound(g_alfabetico.begin(), g_alfabetico.end(), *ultima) - g_alfabetico.begin()) : 0;
}
int Candidatas(int n) { return g_azar ? g_cola_azar.Quedan() : n; }
int Candidata(int k, int n) {  // the one whose turn it is (k = 0) and those after it
  return g_azar ? g_cola_azar.En(k) : g_alfabetico[(g_inicio + size_t(k)) % size_t(n)].indice;
}

// The game's songs: the EA Trax list in use (row 0 in the menus, 1 in the races) and the songs it has on, one bit each
// (TraxMask; the game looks at 28 only).
constexpr uint32_t kListaEATrax = 0x82A327B0;
constexpr int kMaxEATrax = 28;
std::atomic<int> g_fila_eatrax{-1};
nfsmw::musica::ColaAzar g_azar_juego[2] = {nfsmw::musica::ColaAzar(g_semilla ^ 0x9E3779B9u),
                                           nfsmw::musica::ColaAzar(g_semilla ^ 0x7F4A7C15u)};
uint32_t g_mascara_azar[2] = {};  // the one each queue was made with (0: none)

uint32_t MascaraEATrax(uint8_t* base, int fila) {
  if (fila < 0 || fila > 1) return 0;
  const uint32_t inicio = Leer32(base, kVectorEATrax + 4), fin = Leer32(base, kVectorEATrax + 8);
  if (!inicio || fin <= inicio) return 0;
  const int n = std::min(int((fin - inicio) / 4), kMaxEATrax);
  return Leer32(base, kListaEATrax + uint32_t(fila) * 24) & ((1u << n) - 1);
}

Puesto PuestoEATrax(uint8_t* base, int indice) {
  const uint32_t info = Leer32(base, Leer32(base, kVectorEATrax + 4) + 4 * uint32_t(indice));
  const uint32_t texto = info ? Leer32(base, info) : 0;
  std::string titulo;
  for (uint32_t k = 0; texto && k < 128; ++k) {
    const char ch = char(*nfsmw::audio_nativo::Dir(base, texto + k));
    if (!ch) break;
    titulo.push_back(ch);
  }
  return {nfsmw::musica::ClaveTitulo(titulo), true, indice};
}

// The game's song whose turn it is (indice -1: none).
Puesto SiguienteEATrax(uint8_t* base, int fila) {
  Puesto mejor;
  const uint32_t mascara = MascaraEATrax(base, fila);
  if (!mascara) return mejor;
  if (REXCVAR_GET(nfsmw_musica_azar)) {
    auto& cola = g_azar_juego[fila];
    if (g_mascara_azar[fila] != mascara) cola.Reiniciar(g_ultima_juego.indice);
    g_mascara_azar[fila] = mascara;
    cola.Ajustar(kMaxEATrax, [&](int i) { return (mascara >> i & 1) != 0; });
    return cola.Quedan() > 0 ? PuestoEATrax(base, cola.En(0)) : mejor;
  }
  g_mascara_azar[0] = g_mascara_azar[1] = 0;  // new queues when it goes back to random
  const Puesto* ultima = UltimaDe(true);
  for (int i = 0; i < kMaxEATrax; ++i) {
    if (!(mascara >> i & 1)) continue;
    Puesto p = PuestoEATrax(base, i);
    if (mejor.indice < 0 || nfsmw::musica::VaAntes(p, mejor, ultima)) mejor = std::move(p);
  }
  return mejor;
}

// One of the game's starts: the order goes on from it. The game can send its event more than once.
void OrdenDesdeEATrax(uint8_t* base, int indice, bool anterior) {
  std::lock_guard<std::mutex> l(g_mutex);
  if (!anterior && g_ultima_es_juego && g_ultima_juego.indice == indice) return;
  g_ultima_juego = PuestoEATrax(base, indice);
  g_ultima_es_juego = true;
  const int fila = g_fila_eatrax.load(std::memory_order_acquire);
  if (fila < 0 || fila > 1 || !g_mascara_azar[fila]) return;
  if (anterior) {
    g_azar_juego[fila].Volver(indice);
  } else {
    g_azar_juego[fila].Elegida(indice);
  }
}

// The songs that have to be in the guest's memory: the one playing, the one about to play, the next two of the order
// that can be used and the last two of the player's in the history (the current one and that of "previous"). With
// g_mutex held.
std::vector<int> Ventana(int n) {
  std::vector<int> v;
  const auto poner = [&](int i) {
    if (i >= 0 && i < n && std::find(v.begin(), v.end(), i) == v.end()) v.push_back(i);
  };
  poner(g_sonando.load(std::memory_order_acquire));
  poner(g_pendiente.load(std::memory_order_acquire));
  AjustarOrden(n);
  for (int k = 0, puestas = 0, de = Candidatas(n); k < de && puestas < 2; ++k) {
    const int i = Candidata(k, n);
    if (!Usable(g_canciones[size_t(i)])) continue;
    poner(i);
    ++puestas;
  }
  std::lock_guard<std::mutex> l(g_mutex_historial);
  int propias = 0;
  for (auto it = g_historial.rbegin(); it != g_historial.rend() && propias < 2; ++it) {
    if (it->propia) {
      poner(it->indice);
      ++propias;
    }
  }
  return v;
}

// The first of the player's songs in memory from `desde` (in order, starting again at the end), or -1 if there is
// none. Never the one already playing, unless it is the only one asked for (desde) or the only one in the catalogue.
int CargadaDesde(int desde) {
  std::lock_guard<std::mutex> l(g_mutex);
  const int n = int(g_canciones.size());
  const int sonando = g_sonando.load(std::memory_order_acquire);
  for (int k = 0; k < n; ++k) {
    const int i = ((desde % n) + k) % n;
    if (g_canciones[size_t(i)].direccion && !g_canciones[size_t(i)].quitada && (i != sonando || k == 0 || n == 1)) return i;
  }
  return -1;
}

// The same from the one whose turn it is, in the order in use (random or alphabetical). With g_mutex held.
int CargadaQueToca() {
  const int n = int(g_canciones.size());
  const int sonando = g_sonando.load(std::memory_order_acquire);
  if (n > 0) AjustarOrden(n);
  for (int k = 0, de = n > 0 ? Candidatas(n) : 0; k < de; ++k) {
    const int i = Candidata(k, n);
    const Cancion& c = g_canciones[size_t(i)];
    if (c.direccion && !c.quitada && (i != sonando || n == 1)) return i;
  }
  return -1;
}
int CargadaDelOrden() {
  std::lock_guard<std::mutex> l(g_mutex);
  return CargadaQueToca();
}

// `mezclar` in alphabetical order: true if the one whose turn it is is an own song (of those already in memory).
bool AntesLaPropia(uint8_t* base) {
  std::lock_guard<std::mutex> l(g_mutex);
  const int propia = CargadaQueToca();
  if (propia < 0) return false;
  const Puesto del_juego = SiguienteEATrax(base, g_fila_eatrax.load(std::memory_order_acquire));
  if (del_juego.indice < 0) return true;
  const Puesto p{nfsmw::musica::ClaveTitulo(g_canciones[size_t(propia)].titulo), false, propia};
  return nfsmw::musica::VaAntes(p, del_juego, UltimaDe(false));
}

// The song chosen: the order goes on from it.
void OrdenDesde(int propia, bool anterior) {
  std::lock_guard<std::mutex> l(g_mutex);
  g_ultima_propia = {nfsmw::musica::ClaveTitulo(g_canciones[size_t(propia)].titulo), false, propia};
  g_ultima_es_juego = false;
  if (!g_azar) return;
  if (anterior) {
    g_cola_azar.Volver(propia);
  } else {
    g_cola_azar.Elegida(propia);
  }
}

// (MEGA) With the player's songs only, the next song is waited for until it is prepared (one from MEGA takes some 20
// s the first time); meanwhile the current one goes on.
int SiguienteSinPreparar() {
  if (REXCVAR_GET(nfsmw_musica_modo) != "propias") return -1;
  std::lock_guard<std::mutex> l(g_mutex);
  const int n = int(g_canciones.size());
  if (n < 2) return -1;
  AjustarOrden(n);
  for (int k = 0, de = Candidatas(n); k < de; ++k) {
    const int i = Candidata(k, n);
    if (Usable(g_canciones[size_t(i)])) return g_canciones[size_t(i)].direccion ? -1 : i;
  }
  return -1;
}

// The MEGA folder again, without closing the game. The songs' numbers do not change (the one playing, the history and
// the order use them): new ones go at the end, those no longer there are marked, and the texts that change
// (canciones.ini or the file name) are put in by Subir() on a game thread.
void RefrescarMega(const std::string& enlace) {
  std::vector<Cancion> ahora;
  if (!CatalogoMega(enlace, ahora)) return;
  int nuevas = 0, quitadas = 0, cambiadas = 0;
  std::lock_guard<std::mutex> l(g_mutex);
  const size_t antes = g_canciones.size();
  for (size_t i = 0; i < antes; ++i) {
    Cancion& e = g_canciones[i];
    if (e.fuente != kFuenteMega) continue;
    const auto f = std::find_if(ahora.begin(), ahora.end(), [&](const Cancion& c) { return c.mega.handle == e.mega.handle; });
    const bool falta = f == ahora.end();
    quitadas += falta && !e.quitada;
    e.quitada = falta;
    if (falta) continue;
    if ((f->textos_ini || (f->nombre != e.nombre && !e.con_etiquetas)) &&
        (f->titulo != e.titulo || f->artista != e.artista || f->album != e.album)) {
      e.titulo = f->titulo;
      e.artista = f->artista;
      e.album = f->album;
      e.textos_nuevos = true;
      ++cambiadas;
    }
    e.textos_ini = f->textos_ini;
    e.nombre = f->nombre;
  }
  for (Cancion& c : ahora) {
    if (std::any_of(g_canciones.begin(), g_canciones.begin() + std::ptrdiff_t(antes),
                    [&](const Cancion& e) { return e.fuente == kFuenteMega && e.mega.handle == c.mega.handle; })) {
      continue;
    }
    c.indice = int(g_canciones.size());
    g_canciones.push_back(std::move(c));
    ++nuevas;
  }
  g_listas.store(int(g_canciones.size()), std::memory_order_release);
  REXLOG_INFO("[musica] MEGA: carpeta releida: {} nuevas, {} quitadas, {} con otro titulo", nuevas, quitadas, cambiadas);
}

void Preparar() {
#ifdef __SWITCH__
  // At the same priority as the game's threads Horizon does not share the time out: the game was left without a turn
  // for 200-500 ms while FFmpeg decoded MP3 files (hitches in the grid cutscene and the countdown). So: the lowest
  // priority, with its result in the log, core 3 (the system's: the game threads that share it have a higher
  // priority) and a yield every millisecond (CederTurno), in case the priority does not go down.
  const bool prioridad_ok = nfsmw::hilos::PrioridadHiloActual(0x3E);  // below the game's threads (0x3B)
  const bool nucleo_ok = R_SUCCEEDED(svcSetThreadCoreMask(CUR_THREAD_HANDLE, 3, 1u << 3));
  s32 prioridad_real = -1;
  svcGetThreadPriority(&prioridad_real, CUR_THREAD_HANDLE);
  REXLOG_INFO("[musica] hilo de preparacion: prioridad 0x3E {} (queda en 0x{:X}), nucleo 3 {}; cede el turno cada {} ms",
              prioridad_ok ? "aceptada" : "RECHAZADA", prioridad_real, nucleo_ok ? "aceptado" : "RECHAZADO",
              kCederCadaMs);
#elif defined(_WIN32)
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);  // on the PC it takes no time from the game either
#endif
  const std::filesystem::path carpeta = rex::filesystem::GetExecutableFolder() / "music";
  std::error_code ec;
  std::vector<Cancion> catalogo;
  // With a MEGA link, its songs; if it cannot be read, those of the music folder.
  const std::string enlace = REXCVAR_GET(nfsmw_musica_mega);
  const bool mega = !enlace.empty() && CatalogoMega(enlace, catalogo) && !catalogo.empty();
  bool paquete = false;
  if (!mega) {
    catalogo.clear();
    if (!std::filesystem::is_directory(carpeta, ec)) {
      REXLOG_INFO("[musica] sin carpeta {}: solo las canciones del juego", carpeta.string());
    } else {
    // With music.nfsmw, that file wins and the folder's MP3 files are not looked at.
    paquete = std::filesystem::is_regular_file(carpeta / "music.nfsmw", ec);
    if (paquete) {
      CatalogoPaquete(carpeta / "music.nfsmw", catalogo);
    } else {
      CatalogoMp3(carpeta, catalogo);
    }
    }
  }
  if (catalogo.empty()) {
    REXLOG_INFO("[musica] {} sin canciones: solo las del juego", paquete ? "music.nfsmw" : "la carpeta music");
    if (enlace.empty()) return;  // with a link, MEGA's may come later (RefrescarMega)
  }
  for (size_t i = 0; i < catalogo.size(); ++i) catalogo[i].indice = int(i);
  {
    std::lock_guard<std::mutex> l(g_mutex);
    g_canciones = std::move(catalogo);
    g_listas.store(int(g_canciones.size()), std::memory_order_release);
  }
  REXLOG_INFO("[musica] catalogo: {} canciones ({}); en memoria solo la ventana (la que suena, las dos siguientes y la "
              "anterior)", g_listas.load(std::memory_order_acquire), mega ? "MEGA" : paquete ? "music.nfsmw" : "MP3");
  // For ever, prepares the window's missing songs, one at a time.
  for (;;) {
    if (g_pedir_refresco.exchange(false, std::memory_order_acq_rel) && !enlace.empty() &&
        !g_sin_refresco.load(std::memory_order_acquire)) {
      RefrescarMega(enlace);
    }
    Cancion c;
    bool hay = false;
    {
      std::lock_guard<std::mutex> l(g_mutex);
      for (const int i : Ventana(int(g_canciones.size()))) {
        Cancion& e = g_canciones[size_t(i)];
        if (!e.direccion && !e.preparando && Usable(e)) {
          e.preparando = true;
          c = e;
          hay = true;
          break;
        }
      }
    }
    if (!hay) {
      std::this_thread::sleep_for(std::chrono::milliseconds(250));
      continue;
    }
    const bool bien = PrepararCancion(c);
    std::lock_guard<std::mutex> l(g_mutex);
    if (bien) {
      g_preparadas.push_back(std::move(c));
    } else {
      g_canciones[size_t(c.indice)].preparando = false;
      g_canciones[size_t(c.indice)].fallida = true;
    }
  }
}

int64_t MsMusica() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

// Uploads the prepared songs to the guest's memory and removes those that have been 15 s outside the window (in case
// the game still reads the one just cut). Only from a game thread (the hooks): allocating guest memory from the
// background thread while the game allocates its own could close the game.
void Subir() {
  auto* memoria = rex::system::kernel_state() ? rex::system::kernel_state()->memory() : nullptr;
  if (!memoria || g_listas.load(std::memory_order_acquire) == 0) return;
  std::vector<Cancion> nuevas;
  {
    std::lock_guard<std::mutex> l(g_mutex);
    nuevas.swap(g_preparadas);
  }
  for (Cancion& c : nuevas) {
    const uint32_t direccion = memoria->SystemHeapAlloc(c.bytes, 0x80);
    if (direccion) {
      std::memcpy(memoria->TranslateVirtual(direccion), c.flujo->data(), c.bytes);
      NFSMW_STORE_CARDS_HOST(memoria->TranslateVirtual(direccion), c.bytes);
    }
    std::lock_guard<std::mutex> l(g_mutex);
    Cancion& e = g_canciones[size_t(c.indice)];
    e.preparando = false;
    if (!direccion) {
      e.fallida = true;
      REXLOG_WARN("[musica] {}: sin memoria del invitado para {} bytes", c.nombre, c.bytes);
      continue;
    }
    e.direccion = direccion;
    e.bytes = c.bytes;
    e.ms = c.ms;
    e.hz = c.hz;
    e.muestras = c.muestras;
    e.sonoridad_db = c.sonoridad_db;
    e.ganancia_db = c.ganancia_db;
    e.segundos_preparar = c.segundos_preparar;
    e.fuera_desde_ms = 0;
    if (!e.dir_titulo) {  // the texts stay for ever (the notice keeps the pointers)
      if (!e.textos_nuevos) {  // if they changed while it was being prepared, the new ones win
        e.titulo = c.titulo;  // the tags of a MEGA download
        e.artista = c.artista;
        e.album = c.album;
        e.con_etiquetas = c.con_etiquetas;
      }
      e.textos_nuevos = false;
      e.dir_titulo = CadenaInvitado(memoria, e.titulo);
      e.dir_artista = CadenaInvitado(memoria, e.artista);
      e.dir_album = CadenaInvitado(memoria, e.album);
    }
    REXLOG_INFO("[musica] lista: {} ({:.1f} s, {} Hz, {} muestras, {:.1f} MB en 0x{:08X}), preparada en {:.1f} s; "
                "aviso: titulo «{}», artista «{}», album «{}»; sonoridad {:.1f} dBFS, ganancia fija {:+.1f} dB (build 226)",
                e.nombre, e.ms / 1000.0, e.hz, e.muestras, e.bytes / 1048576.0, direccion, e.segundos_preparar,
                e.titulo, e.artista, e.album, e.sonoridad_db, e.ganancia_db);
  }
  // Those that leave the window, once a second.
  static int64_t ultimo_repaso = 0;
  const int64_t ahora = MsMusica();
  if (ahora - ultimo_repaso >= 1000) {
    ultimo_repaso = ahora;
    std::lock_guard<std::mutex> l(g_mutex);
    const std::vector<int> ventana = Ventana(int(g_canciones.size()));
    for (Cancion& e : g_canciones) {
      if (e.textos_nuevos && e.dir_titulo) {  // the old strings stay: the notice may hold pointers to them
        e.dir_titulo = CadenaInvitado(memoria, e.titulo);
        e.dir_artista = CadenaInvitado(memoria, e.artista);
        e.dir_album = CadenaInvitado(memoria, e.album);
        e.textos_nuevos = false;
      }
      if (!e.direccion) continue;
      if (std::find(ventana.begin(), ventana.end(), e.indice) != ventana.end()) {
        e.fuera_desde_ms = 0;
      } else if (!e.fuera_desde_ms) {
        e.fuera_desde_ms = ahora;
      } else if (ahora - e.fuera_desde_ms >= 15000) {
        memoria->SystemHeapFree(e.direccion);
        REXLOG_INFO("[musica] fuera de la memoria: {} ({:.1f} MB)", e.nombre, e.bytes / 1048576.0);
        e.direccion = 0;
        e.fuera_desde_ms = 0;
      }
    }
  }
  // The game asks for the menus' first song before one of the player's is ready. With the player's songs only, when
  // the first is ready and one of the game's plays in the menus (not in a race: there it may be the pursuit's), it
  // goes on to the player's.
  if (!nuevas.empty() && !g_avisada_primera.exchange(true, std::memory_order_acq_rel) &&
      REXCVAR_GET(nfsmw_musica_modo) == "propias" && g_juego_pidio.load(std::memory_order_acquire) &&
      g_sonando.load(std::memory_order_acquire) < 0) {
    const auto* p = memoria->TranslateVirtual<const uint8_t*>(0x82A39AD8);  // the game's state: 6 = in a race
    uint32_t estado;
    std::memcpy(&estado, p, 4);
    if (__builtin_bswap32(estado) != 6) {
      g_pedir_siguiente.store(true, std::memory_order_release);
      REXLOG_INFO("[musica] la primera propia ya esta lista: deja la del juego que sonaba en los menus");
    }
  }
}

void Arrancar() {
  if (!REXCVAR_GET(nfsmw_musica_propia)) return;
  std::call_once(g_arranque, [] { g_hilo = std::thread(Preparar); });
}

Cancion CancionNumero(int i) {
  std::lock_guard<std::mutex> l(g_mutex);
  return g_canciones[size_t(i)];
}

// By nfsmw_musica_modo, whether the song EA Trax asks for now is the player's. Only called with an EA Trax event.
std::atomic<uint32_t> g_peticiones{0};
bool EsEventoEATrax(uint8_t* base, uint32_t evento);
bool TocaPropia(uint8_t* base) {
  const std::string modo = REXCVAR_GET(nfsmw_musica_modo);
  if (modo == "juego") return false;
  if (modo == "propias") return true;
  if (!REXCVAR_GET(nfsmw_musica_azar)) return AntesLaPropia(base);
  return g_peticiones.fetch_add(1, std::memory_order_relaxed) % 2 == 0;  // mix: the player's goes first
}

// Whether to mix is decided once a song, when it starts (StartLicensedMusic): the game sends more than one EA Trax
// event a song.
std::atomic<int> g_decision{-1};  // -1 not decided, 0 the game's, 1 the player's
void DecidirCancion(uint8_t* base) {
  g_decision.store(TocaPropia(base) ? 1 : 0, std::memory_order_release);
}
bool DecisionCancion(uint8_t* base) {
  int d = g_decision.load(std::memory_order_acquire);
  if (d < 0) {
    DecidirCancion(base);
    d = g_decision.load(std::memory_order_acquire);
  }
  return d == 1;
}

// The position in the EA Trax list of an event's song (-1 if it is not EA Trax's).
int IndiceEATrax(uint8_t* base, uint32_t evento) {
  const uint32_t inicio = Leer32(base, kVectorEATrax + 4), fin = Leer32(base, kVectorEATrax + 8);
  if (!inicio || fin < inicio || fin - inicio > 4 * 256) return -1;
  for (uint32_t p = inicio; p < fin; p += 4) {
    const uint32_t info = Leer32(base, p);
    if (info && Leer32(base, info + 16) == evento) return int((p - inicio) / 4);
  }
  return -1;
}

bool EsEventoEATrax(uint8_t* base, uint32_t evento) {
  const uint32_t inicio = Leer32(base, kVectorEATrax + 4), fin = Leer32(base, kVectorEATrax + 8);
  if (!inicio || fin < inicio || fin - inicio > 4 * 256) return false;
  for (uint32_t p = inicio; p < fin; p += 4) {
    const uint32_t info = Leer32(base, p);
    if (info && Leer32(base, info + 16) == evento) return true;
  }
  return false;
}

//---------------------------------------------------------------------------------------------------------------
// The player (controller shortcuts: ZR + Right next song, ZR + Left the previous one, ZR + Down pause or resume; the
// input driver calls Atajo, rex_switch_music_combo). The controller's thread only asks; the EA Trax state machine does
// it (hook of sub_82201ED8), on the game's thread. It works for the game's songs and for the player's.
//  - Next: the same as when one of the player's ends, StartLicensedMusic.
//  - Pause: what PathFinder's track service does when a music action pauses a track (0x825C6E64): Pause of its stream
//    track (table +0x10, sub_825C19D0, common to all: it keeps the speed at +256 and sets it to 0) and flag 0x40 in
//    track+8; resume, what PATH_resumetracks does (sub_825C4B28): Pause with r4 = 0 (the saved speed comes back) and
//    the flag out. Only the tracks paused here. With PathFinder's lock, as the PATH_ functions (entry sub_825BF398,
//    exit sub_825BF3F0), and each project chosen with sub_825C6AF8.
std::atomic<bool> g_pedir_pausa{false};
std::atomic<bool> g_pausada{false};
std::mutex g_mutex_pausa;  // the list: the EA Trax state machine and the tracks' Play (inside the lock)
uint32_t g_pistas_pausadas[96] = {};
int g_n_pausadas = 0;
constexpr uint32_t kPausaPista = 0x825C19D0;

void Atajo(int accion) {
  if (accion == 1) g_pedir_siguiente.store(true, std::memory_order_release);
  if (accion == 2) g_pedir_anterior.store(true, std::memory_order_release);
  if (accion == 3) g_pedir_pausa.store(true, std::memory_order_release);
}

}  // namespace

REX_EXTERN(__imp__sub_825BF398);  // enters PathFinder's lock (0 = no PathFinder)
REX_EXTERN(__imp__sub_825BF3F0);  // sale
REX_EXTERN(__imp__sub_825C6AF8);  // chooses project r3 (mask r4) as the current one; 0 = no
REX_EXTERN(__imp__sub_825C19D0);  // Pause of a track (r3 = stream track, r4 = 1 pause, 0 resume)

namespace {

// Pauses (true) or resumes (false) the music. false if PathFinder is not there.
bool PausarMusica(PPCContext& ctx, uint8_t* base, bool pausar) {
  PPCContext c = ctx;
  __imp__sub_825BF398(c, base);
  if (c.r3.s32 == 0) return false;
  std::lock_guard<std::mutex> cerrojo(g_mutex_pausa);
  if (pausar) {
    g_n_pausadas = 0;
    for (uint32_t p = 0; p < 4; ++p) {
      c = ctx;
      c.r3.u64 = p;
      c.r4.u64 = 0xFFFFFFFFu;
      __imp__sub_825C6AF8(c, base);
      const uint32_t proyecto = c.r3.u32 ? Leer32(base, kProyectoPathFinder) : 0;
      for (uint32_t i = 0; proyecto && i < 24 && g_n_pausadas < int(std::size(g_pistas_pausadas)); ++i) {
        const uint32_t pista = Leer32(base, proyecto + 64 + 4 * i);
        const uint32_t flujo = pista ? Leer32(base, pista + 300) : 0;
        if (!flujo) continue;
        const uint32_t banderas = Leer32(base, pista + 8);
        if ((banderas & 0x40) || Leer32(base, Leer32(base, flujo) + 16) != kPausaPista) continue;  // already paused
        c = ctx;
        c.r3.u64 = flujo;
        c.r4.u64 = 1;
        __imp__sub_825C19D0(c, base);
        nfsmw::audio_nativo::Escribir32(base, pista + 8, banderas | 0x40);
        g_pistas_pausadas[g_n_pausadas++] = pista;
      }
    }
  } else {
    for (int k = 0; k < g_n_pausadas; ++k) {
      const uint32_t pista = g_pistas_pausadas[k];
      const uint32_t flujo = Leer32(base, pista + 300);
      if (flujo && Leer32(base, Leer32(base, flujo) + 16) == kPausaPista) {
        c = ctx;
        c.r3.u64 = flujo;
        c.r4.u64 = 0;
        __imp__sub_825C19D0(c, base);
      }
      nfsmw::audio_nativo::Escribir32(base, pista + 8, Leer32(base, pista + 8) & ~0x40u);
    }
    g_n_pausadas = 0;
  }
  c = ctx;
  __imp__sub_825BF3F0(c, base);
  return true;
}

// The game puts something on a paused stream track (a pursuit, the next song): after its Play the pause is removed,
// so it is not silent. Inside Play, with PathFinder's lock already held.
void ReanudarSiPausada(PPCContext& ctx, uint8_t* base, uint32_t flujo) {
  if (!g_pausada.load(std::memory_order_acquire)) return;
  std::lock_guard<std::mutex> cerrojo(g_mutex_pausa);
  bool reanudar = false;
  for (int k = 0; k < g_n_pausadas; ++k) {
    const uint32_t pista = g_pistas_pausadas[k];
    if (Leer32(base, pista + 300) != flujo) continue;
    nfsmw::audio_nativo::Escribir32(base, pista + 8, Leer32(base, pista + 8) & ~0x40u);
    g_pistas_pausadas[k--] = g_pistas_pausadas[--g_n_pausadas];
    reanudar = true;
  }
  if (reanudar) {
    PPCContext c = ctx;
    c.r3.u64 = flujo;
    c.r4.u64 = 0;
    __imp__sub_825C19D0(c, base);
    if (g_n_pausadas == 0) g_pausada.store(false, std::memory_order_release);
    REXLOG_INFO("[musica] reproductor: la pista de flujo 0x{:08X} vuelve a sonar (el juego ha puesto otra musica)", flujo);
  }
}

}  // namespace

#ifdef __SWITCH__
extern void (*rex_switch_music_combo)(int action);
namespace {
struct RegistroAtajos {
  RegistroAtajos() { rex_switch_music_combo = &Atajo; }
} g_registro_atajos;
}  // namespace
#endif

// PATH_sendevent (r3 = proyecto, r4 = evento).
REX_EXTERN(__imp__sub_825C5030);
REX_HOOK_RAW(sub_825C5030) {
  Arrancar();
  Subir();
  const uint32_t proyecto = ctx.r3.u32, evento = ctx.r4.u32, lr = uint32_t(ctx.lr);
  const int listas = g_listas.load(std::memory_order_acquire);
  if (listas > 0 && EsEventoEATrax(base, evento)) {
    g_aviso.store(-1, std::memory_order_release);
  }
  const int eatrax = IndiceEATrax(base, evento);
  if (eatrax >= 0 && !g_juego_pidio.exchange(true, std::memory_order_acq_rel)) {
    REXLOG_INFO("[musica] primera cancion de EA Trax que pide el juego (evento 0x{:08X}, estado del juego {}, {} propias listas)",
                evento, int32_t(Leer32(base, 0x82A39AD8)), listas);
  }
  const int forzar = eatrax >= 0 ? g_forzar_tipo.exchange(-1, std::memory_order_acq_rel) : -1;
  // Only a song of the player's that is already in memory plays; if the next one is still being prepared, the next
  // that is ready (and if there is none, the game's).
  int propia = -1;
  bool anterior = false;
  if (forzar == 1 && listas > 0) {
    // "Previous" with one of the player's: that one, and the order goes on from it.
    propia = CargadaDesde(g_forzar_indice.load(std::memory_order_acquire) % listas);
    anterior = true;
  } else if (forzar != 0 && listas > 0 && eatrax >= 0 && DecisionCancion(base)) {
    propia = CargadaDelOrden();
  }
  if (propia >= 0) {
    OrdenDesde(propia, anterior);
    g_pendiente.store(propia, std::memory_order_release);
    g_aviso.store(propia, std::memory_order_release);
    Anotar(true, propia);
    REXLOG_INFO("[musica] el evento 0x{:08X} de EA Trax suena con la propia {} ({}{})", evento, propia,
                CancionNumero(propia).nombre, anterior ? ", la anterior" : "");
  } else if (eatrax >= 0) {
    OrdenDesdeEATrax(base, eatrax, forzar == 0);
    Anotar(false, eatrax);  // one of the game's
  }
  __imp__sub_825C5030(ctx, base);
  if (Sonda()) {
    REXLOG_INFO("[musica] sendevent proyecto 0x{:08X} evento 0x{:08X} desde 0x{:08X} -> {}", proyecto, evento, lr,
                int32_t(ctx.r3.u32));
  }
}

// Play of the stream track (r3 = track, r4 = Wave, r5 = sample in units of 128 bytes, r8 = length in ms).
REX_EXTERN(__imp__sub_825C3408);
REX_HOOK_RAW(sub_825C3408) {
  const uint32_t pista = ctx.r3.u32, wave = ctx.r4.u32, muestra = ctx.r5.u32, r8 = ctx.r8.u32;
  const int pendiente = g_pendiente.exchange(-1, std::memory_order_acq_rel);
  if (pendiente >= 0) {
    const Cancion c = CancionNumero(pendiente);
    // Bank in memory: Play adds sample << 7 to track+268 if it is below track+272. With 0 and the stream's size, it
    // opens the player's stream by the same path as one of the game's banks.
    const uint32_t banco = Leer32(base, pista + 268), tam = Leer32(base, pista + 272);
    nfsmw::audio_nativo::Escribir32(base, pista + 268, c.direccion);
    nfsmw::audio_nativo::Escribir32(base, pista + 272, c.bytes);
    ctx.r5.u64 = 0;
    ctx.r8.u64 = c.ms;
    __imp__sub_825C3408(ctx, base);
    nfsmw::audio_nativo::Escribir32(base, pista + 268, banco);
    nfsmw::audio_nativo::Escribir32(base, pista + 272, tam);
    g_pista_flujo.store(pista, std::memory_order_release);
    g_fin_anotado.store(false, std::memory_order_release);
    g_sonando.store(pendiente, std::memory_order_release);
    REXLOG_INFO("[musica] suena la propia {} ({}, {:.1f} s) en la pista 0x{:08X} en vez de la Wave {} -> {}", pendiente,
                c.nombre, c.ms / 1000.0, pista, int32_t(wave), int32_t(ctx.r3.u32));
    ReanudarSiPausada(ctx, base, pista);
    return;
  }
  if (g_sonando.load(std::memory_order_acquire) >= 0 && pista == g_pista_flujo.load(std::memory_order_acquire)) {
    // The game puts something else on the track (a pursuit, another song): the player's was cut.
    g_sonando.store(-1, std::memory_order_release);
    REXLOG_INFO("[musica] la propia se corta: la pista 0x{:08X} pasa a la Wave {}", pista, int32_t(wave));
  }
  __imp__sub_825C3408(ctx, base);
  ReanudarSiPausada(ctx, base, pista);
  if (Sonda()) {
    REXLOG_INFO("[musica] Play pista 0x{:08X} wave {} muestra {} (desplazamiento 0x{:X}) r8 {} -> {}", pista,
                int32_t(wave), muestra, uint64_t(muestra) << 7, int32_t(r8), int32_t(ctx.r3.u32));
  }
}

// Time left in the queue of a PathFinder track (r3 = track, returns ms).
REX_EXTERN(__imp__sub_825C9040);
REX_EXTERN(__imp__sub_821D5188);

// PathFinder's next node (r3 = the track's index). The track service calls it when the queue has less left than its
// margin.
REX_EXTERN(__imp__sub_825C9560);
REX_HOOK_RAW(sub_825C9560) {
  const uint32_t indice = ctx.r3.u32;
  if (g_sonando.load(std::memory_order_acquire) >= 0 && indice < 40) {
    const uint32_t proyecto = Leer32(base, kProyectoPathFinder);
    const uint32_t pista = proyecto ? Leer32(base, proyecto + 64 + 4 * indice) : 0;
    if (pista && Leer32(base, pista + 300) == g_pista_flujo.load(std::memory_order_acquire)) {
      // Nothing is queued while the player's song plays, nor when it ends (like XNFS's QUEUENODECAVE).
      PPCContext c = ctx;
      c.r3.u64 = pista;
      __imp__sub_825C9040(c, base);
      const int32_t queda = int32_t(c.r3.u32);
      if (queda <= kQuedaParaAcabarMs && !g_fin_anotado.exchange(true, std::memory_order_acq_rel)) {
        // The EA Trax state machine (hook of sub_82201ED8, on its thread) starts the next song. Sending the CALLBACK
        // id 1 an original's queue node sends is not enough (the track's state stays at 4 and the game does not go
        // on), nor is leaving the track empty.
        g_pasar_siguiente.store(true, std::memory_order_release);
        REXLOG_INFO("[musica] acaba la propia {} (quedan {} ms): a la cancion siguiente",
                    g_sonando.load(std::memory_order_acquire), queda);
      }
      return;
    }
  }
  __imp__sub_825C9560(ctx, base);
  if (Sonda()) {
    REXLOG_INFO("[musica] nodo siguiente pista {} -> {}", indice, int32_t(ctx.r3.u32));
  }
}

// PathFinder's CALLBACK (r3 = project, r4 = id: 0 PursuitID, 1 and 2 InteractiveDone).
REX_HOOK_RAW(sub_821D5188) {
  if (Sonda()) {
    REXLOG_INFO("[musica] CALLBACK de PathFinder r3 0x{:08X} id {} r5 0x{:08X} desde 0x{:08X}", ctx.r3.u32,
                ctx.r4.u32, ctx.r5.u32, uint32_t(ctx.lr));
  }
  __imp__sub_821D5188(ctx, base);
}

// Without the pursuit music (nfsmw_musica_persecucion = false) the EA Trax songs go on. The game already knows how:
// InteractiveMusicMode = 0 in the audio settings in use ([0x82A2BFFC] + 36, field +40) and in the profile's
// ([0x82A2C684] + 16, field +124). Here only whoever decides the music sees it at 0, while it decides: the profile
// and the game's option stay as they were. It is read by the EA Trax state machine (inside sub_82202678),
// StartLicensedMusic and the director of the pursuit music (sub_8249C788, which takes it as finished with 0).
class SinPersecucion {
 public:
  explicit SinPersecucion(uint8_t* base) : base_(base) {
    if (REXCVAR_GET(nfsmw_musica_persecucion)) return;
    cerrojo_.lock();
    activo_ = true;
    if (nivel_++) return;
    const uint32_t sonido = Leer32(base, 0x82A2BFFC), datos = Leer32(base, 0x82A2C684);
    const uint32_t en_uso = sonido ? Leer32(base, sonido + 36) : 0, perfil = datos ? Leer32(base, datos + 16) : 0;
    dir_[0] = en_uso ? en_uso + 40 : 0;
    dir_[1] = perfil ? perfil + 124 : 0;
    for (int k = 0; k < 2; ++k) {
      valor_[k] = dir_[k] ? Leer32(base, dir_[k]) : 0;
      if (valor_[k]) nfsmw::audio_nativo::Escribir32(base, dir_[k], 0);
    }
  }
  ~SinPersecucion() {
    if (!activo_) return;
    if (--nivel_ == 0) {
      for (int k = 1; k >= 0; --k) {  // in reverse: if the two fields are the same one, the real value is left
        if (valor_[k]) nfsmw::audio_nativo::Escribir32(base_, dir_[k], valor_[k]);
      }
    }
    cerrojo_.unlock();
  }
  SinPersecucion(const SinPersecucion&) = delete;
  SinPersecucion& operator=(const SinPersecucion&) = delete;

 private:
  uint8_t* base_;
  bool activo_ = false;
  static inline std::recursive_mutex cerrojo_;
  static inline int nivel_ = 0;
  static inline uint32_t dir_[2] = {}, valor_[2] = {};
};

REX_EXTERN(__imp__sub_8249C788);
REX_HOOK_RAW(sub_8249C788) {
  SinPersecucion sin(base);
  __imp__sub_8249C788(ctx, base);
}

// StartLicensedMusic (r3 = SFXObj_PFEATrax).
REX_EXTERN(__imp__sub_82200ED8);
REX_HOOK_RAW(sub_82200ED8) {
  SinPersecucion sin(base);
  Arrancar();
  g_fila_eatrax.store(int32_t(Leer32(base, ctx.r3.u32 + 336)), std::memory_order_release);
  if (g_listas.load(std::memory_order_acquire) > 0) DecidirCancion(base);
  if (Sonda()) {
    REXLOG_INFO("[musica] StartLicensedMusic objeto 0x{:08X} desde 0x{:08X}", ctx.r3.u32, uint32_t(ctx.lr));
  }
  __imp__sub_82200ED8(ctx, base);
}

// The player's requests, on a game thread. From the EA Trax update (sub_82202678) and from its state machine: with
// the track paused the game stops calling the state machine, so the pause is removed from the update.
void AtenderReproductor(PPCContext& ctx, uint8_t* base) {
  if (!g_juego_pidio.load(std::memory_order_acquire)) {  // in the intro there is no song to change
    g_pedir_pausa.store(false, std::memory_order_relaxed);
    g_pedir_anterior.store(false, std::memory_order_relaxed);
    g_pedir_siguiente.store(false, std::memory_order_relaxed);
    return;
  }
  // The player (ZR + Down / ZR + Right). The next song removes the pause first. PathFinder's lock is tried without
  // waiting (sub_8261AFE0 with timeout 0): if it is taken, the request stays for the next update.
  if (g_pedir_pausa.exchange(false, std::memory_order_acq_rel)) {
    const bool pausar = !g_pausada.load(std::memory_order_acquire);
    if (PausarMusica(ctx, base, pausar)) {
      g_pausada.store(pausar, std::memory_order_release);
      REXLOG_INFO("[musica] reproductor: {} ({} pistas)", pausar ? "en pausa" : "reanudada",
                  pausar ? g_n_pausadas : 0);
    } else {
      g_pedir_pausa.store(true, std::memory_order_release);
      static uint32_t reintentos = 0;
      if (++reintentos % 30 == 1) {
        REXLOG_INFO("[musica] reproductor: el cerrojo de PathFinder esta ocupado ({} intentos)", reintentos);
      }
    }
  }
  if (g_pedir_anterior.load(std::memory_order_acquire)) {
    const bool en_pausa = g_pausada.load(std::memory_order_acquire);
    if (!en_pausa || PausarMusica(ctx, base, false)) {
      g_pausada.store(false, std::memory_order_release);
      g_pedir_anterior.store(false, std::memory_order_release);
      // The one before last (the last is playing); with only one, that one starts again. Both leave the history: the
      // forced one goes back in when it plays.
      Sonada objetivo{false, -1};
      {
        std::lock_guard<std::mutex> l(g_mutex_historial);
        if (!g_historial.empty()) {
          const size_t n = g_historial.size();
          objetivo = g_historial[n >= 2 ? n - 2 : 0];
          g_historial.resize(n >= 2 ? n - 2 : 0);
        }
      }
      if (objetivo.indice >= 0) {
        g_forzar_indice.store(objetivo.indice, std::memory_order_release);
        g_forzar_tipo.store(objetivo.propia ? 1 : 0, std::memory_order_release);
      }
      g_aviso_rapido.store(true, std::memory_order_release);
      REXLOG_INFO("[musica] reproductor: cancion anterior ({} {})", objetivo.propia ? "propia" : "del juego",
                  objetivo.indice);
      g_pasar_siguiente.store(true, std::memory_order_release);
    }
  }
  static int esperando = -1;
  const int sin_preparar = g_pedir_siguiente.load(std::memory_order_acquire) ? SiguienteSinPreparar() : -1;
  if (sin_preparar >= 0) {
    if (esperando != sin_preparar) {
      esperando = sin_preparar;
      REXLOG_INFO("[musica] reproductor: la siguiente ({}) aun se prepara; sonara en cuanto este lista",
                  CancionNumero(sin_preparar).nombre);
    }
  } else if (g_pedir_siguiente.load(std::memory_order_acquire)) {
    esperando = -1;
    const bool en_pausa = g_pausada.load(std::memory_order_acquire);
    if (!en_pausa || PausarMusica(ctx, base, false)) {
      g_pausada.store(false, std::memory_order_release);
      g_pedir_siguiente.store(false, std::memory_order_release);
      g_aviso_rapido.store(true, std::memory_order_release);
      REXLOG_INFO("[musica] reproductor: cancion siguiente{}", en_pausa ? " (sin la pausa)" : "");
      g_pasar_siguiente.store(true, std::memory_order_release);
    }
  }
}

// The EA Trax playlist (r3 = SFXObj_PFEATrax; StartLicensedMusic calls it at 0x822010E4): it chooses the next song of
// row [object+336] of table 0x82A327B0 (24 bytes a row: +12 the last, +16 the chosen one, which StartLicensedMusic
// reads right after). "Previous" with one of the game's: the chosen one becomes that one.
REX_EXTERN(__imp__sub_82203040);
REX_HOOK_RAW(sub_82203040) {
  const uint32_t objeto = ctx.r3.u32;
  __imp__sub_82203040(ctx, base);
  if (g_forzar_tipo.load(std::memory_order_acquire) != 0) {
    // The game's song, random or alphabetical (nfsmw_musica_azar), instead of the one its list chooses. Not when an own
    // song is about to play: the chosen one only lends it its event.
    const int32_t lista = int32_t(Leer32(base, objeto + 336));
    if (lista < 0 || lista > 1 || int32_t(Leer32(base, kListaEATrax + uint32_t(lista) * 24 + 16)) < 0) return;
    if (g_listas.load(std::memory_order_acquire) > 0 && DecisionCancion(base) && CargadaDelOrden() >= 0) return;
    int elegida = -1;
    {
      std::lock_guard<std::mutex> l(g_mutex);
      elegida = SiguienteEATrax(base, lista).indice;
    }
    if (elegida < 0) return;
    nfsmw::audio_nativo::Escribir32(base, kListaEATrax + uint32_t(lista) * 24 + 16, uint32_t(elegida));
    nfsmw::audio_nativo::Escribir32(base, kListaEATrax + uint32_t(lista) * 24 + 12, uint32_t(elegida));
    return;
  }
  const int32_t fila = int32_t(Leer32(base, objeto + 336));
  const int indice = g_forzar_indice.load(std::memory_order_acquire);
  const uint32_t canciones = (Leer32(base, kVectorEATrax + 8) - Leer32(base, kVectorEATrax + 4)) / 4;
  if (fila < 0 || fila > 16 || indice < 0 || uint32_t(indice) >= canciones) return;
  nfsmw::audio_nativo::Escribir32(base, kListaEATrax + uint32_t(fila) * 24 + 16, uint32_t(indice));
  nfsmw::audio_nativo::Escribir32(base, kListaEATrax + uint32_t(fila) * 24 + 12, uint32_t(indice));
  REXLOG_INFO("[musica] reproductor: la lista de EA Trax pone la anterior del juego ({})", indice);
}

// EA Trax update (SFXObj_PFEATrax, virtual table +0x24; r3 = object): it calls the state machine (0x822028E0) when it
// is due. It attends to the player first, also with the music paused.
REX_EXTERN(__imp__sub_82202678);
REX_HOOK_RAW(sub_82202678) {
  Arrancar();
  Subir();
  SinPersecucion sin(base);
  AtenderReproductor(ctx, base);
  __imp__sub_82202678(ctx, base);
}

// EA Trax state machine (r3 = SFXObj_PFEATrax), at each update. It decides when to call StartLicensedMusic: flags at
// +276 (0x4 needed, 0x400 and 0x800 prevent it), bytes +280 and +282, the current track's state at [+316] * 116 + 96
// (with 3 it does not go on) and the mode at +328. The probe notes those fields when they change.
REX_EXTERN(__imp__sub_82201ED8);
REX_EXTERN(__imp__sub_82200ED8);
REX_HOOK_RAW(sub_82201ED8) {
  Arrancar();
  Subir();
  AtenderReproductor(ctx, base);
  if (g_pasar_siguiente.exchange(false, std::memory_order_acq_rel)) {
    // The same this function does when an original ends: StartLicensedMusic (virtual table +0x40) with r4 = 0. It
    // chooses and sends the next song, and its notice.
    g_sonando.store(-1, std::memory_order_release);
    g_aviso_rapido.store(true, std::memory_order_release);  // also when a song ends
    g_fila_eatrax.store(int32_t(Leer32(base, ctx.r3.u32 + 336)), std::memory_order_release);
    if (g_listas.load(std::memory_order_acquire) > 0) DecidirCancion(base);
    const int forzar = g_forzar_tipo.load(std::memory_order_acquire);
    if (forzar >= 0) g_decision.store(forzar, std::memory_order_release);  // "previous": the one of its kind
    PPCContext c = ctx;
    c.r4.u64 = 0;
    __imp__sub_82200ED8(c, base);
    REXLOG_INFO("[musica] cancion siguiente pedida al juego (StartLicensedMusic)");
  }
  if (REXCVAR_GET(nfsmw_musica_sonda)) {
    const uint32_t o = ctx.r3.u32;
    const uint32_t banderas = Leer32(base, o + 276);
    const uint32_t b280 = base[o + 280], b282 = base[o + 282];
    const uint32_t actual = Leer32(base, o + 316);
    const uint32_t estado = actual < 8 ? Leer32(base, o + actual * 116 + 96) : 0xFFFFFFFF;
    const uint32_t modo = Leer32(base, o + 328);
    static uint64_t anterior = 0;
    const uint64_t firma = (uint64_t(banderas) << 32) ^ (uint64_t(b280) << 24) ^ (uint64_t(b282) << 16) ^
                           (uint64_t(actual) << 12) ^ (uint64_t(estado & 0xFF) << 4) ^ modo;
    if (firma != anterior && Sonda()) {
      anterior = firma;
      REXLOG_INFO("[musica] estado de EA Trax: banderas 0x{:08X}, +280 {}, +282 {}, pista {} con estado {}, modo {}",
                  banderas, b280, b282, actual, int32_t(estado), modo);
    }
  }
  __imp__sub_82201ED8(ctx, base);
}

// NotifyChyron (r3 = SFXObj_PFEATrax, [r3+336] = song). If one of the player's plays, the notice carries its texts:
// the same as the original (sub_822ACE30(title, artist, album) and flag 0x40 at +276) with that song's strings. The
// EA_Trax.fng panel opens at once, but its update (sub_822AC8D0) only writes the text straight away in the menus
// (game state 3); elsewhere it waits 5 s (0x82062F9C) from the opening time sub_822ACE30 keeps at its +44 (clock
// 0x82A399AC, 4000 a second). If the player changes the song with the controller, or a song ends and another starts,
// that time becomes 1 (0 is "already written") and the text comes out at the next update; the wait stays only for the
// race's first song.
REX_EXTERN(__imp__sub_82203438);
REX_EXTERN(__imp__sub_822ACE30);
REX_EXTERN(__imp__sub_822D7530);
constexpr uint32_t kPanelAviso = 0x8206E47C;  // "EA_Trax.fng"
constexpr uint32_t kRelojAviso = 0x82A399AC;

void AvisoSinEspera(const PPCContext& ctx, uint8_t* base) {
  if (!g_aviso_rapido.exchange(false, std::memory_order_acq_rel)) return;
  PPCContext c = ctx;
  c.r3.u64 = kPanelAviso;
  __imp__sub_822D7530(c, base);  // the open panel, or 0
  const uint32_t panel = c.r3.u32;
  const bool abierto = panel && Leer32(base, panel + 44) == Leer32(base, kRelojAviso);
  if (abierto) nfsmw::audio_nativo::Escribir32(base, panel + 44, 1);
  REXLOG_INFO("[musica] aviso de EA Trax sin la espera de 5 s: {}", abierto ? "hecho" : "el panel no se ha abierto");
}

// The game is in the same state (0x82A39AD8) as at the previous notice: one song after another in the menus or in the
// race. It changes on entering the race, and the game's wait stays. (In StartLicensedMusic it does not work: the game
// calls it more than once a song when the race loads.)
static bool MismoEstado(uint8_t* base) {
  static std::atomic<uint32_t> ultimo{0xFFFFFFFFu};
  const uint32_t estado = Leer32(base, 0x82A39AD8);
  return ultimo.exchange(estado, std::memory_order_acq_rel) == estado;
}

REX_HOOK_RAW(sub_82203438) {
  if (MismoEstado(base)) g_aviso_rapido.store(true, std::memory_order_release);
  if (Sonda()) {
    REXLOG_INFO("[musica] NotifyChyron objeto 0x{:08X} cancion {} desde 0x{:08X}", ctx.r3.u32,
                int32_t(Leer32(base, ctx.r3.u32 + 336)), uint32_t(ctx.lr));
  }
  const int aviso = g_aviso.load(std::memory_order_acquire);
  if (aviso >= 0) {
    const Cancion c = CancionNumero(aviso);
    const uint32_t objeto = ctx.r3.u32;
    PPCContext a = ctx;
    a.r3.u64 = c.dir_titulo;
    a.r4.u64 = c.dir_artista;
    a.r5.u64 = c.dir_album;
    __imp__sub_822ACE30(a, base);
    nfsmw::audio_nativo::Escribir32(base, objeto + 276, Leer32(base, objeto + 276) | 0x40);
    REXLOG_INFO("[musica] aviso de EA Trax con la propia {}: «{}» / «{}» / «{}»", aviso, c.titulo, c.artista, c.album);
    AvisoSinEspera(ctx, base);
    return;
  }
  __imp__sub_82203438(ctx, base);
  AvisoSinEspera(ctx, base);
}

// ---------------------------------------------------------------------------------------------------------------
// Probe of the music's VOLUME (measures only, nfsmw_musica_sonda_volumen). The game sets it at each EA Trax update
// (sub_82202968, by the levels of its dynamic mix) with PATH_settrackvolume (sub_825C59F0: r3 = PathFinder track, r4
// = 0-100) and a channel filter (sub_825D92D0: r3 = channel, r4 = value). Each change is noted with its time, and
// every 10 s how many calls there were.
REXCVAR_DEFINE_BOOL(nfsmw_musica_sonda_volumen, false, "NFSMW",
                    "Solo medida: anota en el log cada cambio del volumen y del filtro que el juego pone a la musica");

namespace {
std::atomic<uint32_t> g_lineas_volumen{0};
std::atomic<int32_t> g_ultimo_volumen[8] = {-999, -999, -999, -999, -999, -999, -999, -999};
std::atomic<uint32_t> g_pista_volumen[8] = {};
std::atomic<int32_t> g_ultimo_filtro[8] = {-999, -999, -999, -999, -999, -999, -999, -999};
std::atomic<uint32_t> g_llamadas_volumen{0}, g_llamadas_filtro{0};
std::atomic<int64_t> g_resumen_volumen_ms{0};

int64_t MsAhora() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

void ResumenVolumen() {
  const int64_t ahora = MsAhora();
  int64_t antes = g_resumen_volumen_ms.load(std::memory_order_relaxed);
  if (!antes) {
    g_resumen_volumen_ms.store(ahora, std::memory_order_relaxed);
    return;
  }
  if (ahora - antes < 10000 || !g_resumen_volumen_ms.compare_exchange_strong(antes, ahora)) return;
  REXLOG_INFO("[musica] volumen, ultimos {:.1f} s: {} llamadas a PATH_settrackvolume y {} al filtro",
              (ahora - antes) / 1000.0, g_llamadas_volumen.exchange(0), g_llamadas_filtro.exchange(0));
}
}  // namespace

// MUSIC LEVEL IN RACES. The game sets it to 38-43 out of 100 and lowers it to 11-25 in braking and crashes. Only in a
// race (game state 6) and only EA Trax's volume (the call of sub_82202968): the level does not fall more than
// nfsmw_musica_caida_max_db below the normal level of the last 10 s, and then nfsmw_musica_ganancia_db is added (up
// to 100). When the game sets it to 0, that is respected. It is a change over the Xbox 360's mix: with both at 0 it
// is the game's. The menu changes it (Music Gain); 0 by default.
REXCVAR_DEFINE_DOUBLE(nfsmw_musica_ganancia_db, 0.0, "NFSMW",
                      "Subida o bajada de la musica de EA Trax en carrera, en dB (0 = como el juego; build 216). Lo que no "
                      "cabe en el volumen 0-100 del juego se aplica como ganancia del canal, hasta +6 dB mas")
    .range(-10.0, 10.0);
REXCVAR_DEFINE_DOUBLE(nfsmw_musica_caida_max_db, 4.0, "NFSMW",
                      "Cuanto puede bajar como mucho la musica en carrera respecto a su nivel normal, en dB (0 = sin "
                      "limite, como el juego; build 216)");

namespace {
constexpr uint32_t kEstadoJuego = 0x82A39AD8;  // 6 = in a race
constexpr uint32_t kVueltaVolumenEATrax = 0x82202C58;
int32_t g_niveles[300] = {};  // the last 10 s of the level the game asks for (30 a second); game thread only
int g_nivel_pos = 0;
std::atomic<uint32_t> g_ajustes_musica{0};

// What the rise does not fit in 0-100 (PATH_settrackvolume's limit): a multiplier for the channel's gain, which
// sub_825C3018 computes inside that same call and passes to sub_825D8FA0 (a float the game stores without a limit).
thread_local double t_extra_musica = 1.0;
thread_local bool t_en_volumen_musica = false;

int32_t AjustarVolumenMusica(uint8_t* base, int32_t pedido) {
  t_extra_musica = 1.0;
  const double ganancia_db = REXCVAR_GET(nfsmw_musica_ganancia_db);
  const double caida_db = REXCVAR_GET(nfsmw_musica_caida_max_db);
  if (Leer32(base, kEstadoJuego) != 6 || pedido <= 0 || (ganancia_db == 0.0 && caida_db <= 0.0)) {
    return pedido;
  }
  g_niveles[g_nivel_pos] = pedido;
  g_nivel_pos = (g_nivel_pos + 1) % 300;
  int32_t normal = 0;
  for (int32_t n : g_niveles) normal = std::max(normal, n);
  double nivel = pedido;
  if (caida_db > 0.0) nivel = std::max(nivel, normal * std::pow(10.0, -caida_db / 20.0));
  nivel *= std::pow(10.0, ganancia_db / 20.0);
  const int32_t final_ = std::clamp(int32_t(nivel + 0.5), 1, 100);
  if (nivel > 100.0) t_extra_musica = std::min(nivel / 100.0, 2.0);
  if (g_ajustes_musica.fetch_add(1, std::memory_order_relaxed) % 300 == 0) {
    REXLOG_INFO("[musica] nivel en carrera: el juego pide {}, normal {}, queda {} x {:.2f} en el canal (+{:.1f} dB, "
                "caida max {:.1f} dB)",
                pedido, normal, final_, t_extra_musica, ganancia_db, caida_db);
  }
  return final_;
}
}  // namespace

REX_EXTERN(__imp__sub_825C59F0);
REX_HOOK_RAW(sub_825C59F0) {
  const bool musica = uint32_t(ctx.lr) == kVueltaVolumenEATrax;
  if (musica) {
    const int32_t ajustado = AjustarVolumenMusica(base, int8_t(ctx.r4.u8));
    ctx.r4.u64 = uint64_t(int64_t(ajustado));
    t_en_volumen_musica = true;
  }
  struct Salir {
    bool activo;
    ~Salir() {
      if (activo) t_en_volumen_musica = false;
    }
  } salir{musica};
  if (REXCVAR_GET(nfsmw_musica_sonda_volumen)) {
    const uint32_t pista = ctx.r3.u32;
    const int32_t volumen = int8_t(ctx.r4.u8);
    g_llamadas_volumen.fetch_add(1, std::memory_order_relaxed);
    int ranura = -1;
    for (int i = 0; i < 8 && ranura < 0; ++i) {
      uint32_t v = g_pista_volumen[i].load(std::memory_order_relaxed);
      if (v == pista) ranura = i;
      else if (v == 0 && g_pista_volumen[i].compare_exchange_strong(v, pista)) ranura = i;
    }
    if (ranura >= 0) {
      const int32_t antes = g_ultimo_volumen[ranura].exchange(volumen, std::memory_order_relaxed);
      if (antes != volumen && g_lineas_volumen.fetch_add(1, std::memory_order_relaxed) < 6000) {
        REXLOG_INFO("[musica] volumen de la pista 0x{:08X}: {} -> {} (desde 0x{:08X})", pista, antes, volumen,
                    uint32_t(ctx.lr));
      }
    }
    ResumenVolumen();
  }
  __imp__sub_825C59F0(ctx, base);
}

REX_EXTERN(__imp__sub_825D92D0);
REX_HOOK_RAW(sub_825D92D0) {
  if (REXCVAR_GET(nfsmw_musica_sonda_volumen)) {
    const uint32_t canal = ctx.r3.u32;
    const int32_t valor = int32_t(ctx.r4.u32);
    g_llamadas_filtro.fetch_add(1, std::memory_order_relaxed);
    if (canal < 8) {
      const int32_t antes = g_ultimo_filtro[canal].exchange(valor, std::memory_order_relaxed);
      if (antes != valor && g_lineas_volumen.fetch_add(1, std::memory_order_relaxed) < 6000) {
        REXLOG_INFO("[musica] filtro del canal {}: {} -> {} (desde 0x{:08X})", canal, antes, valor, uint32_t(ctx.lr));
      }
    }
  }
  __imp__sub_825D92D0(ctx, base);
}

// A channel's gain (r3 = channel, f1 = gain). Inside the volume of the EA Trax music in a race (above), it is
// multiplied by what the rise did not fit in 0-100.
REX_EXTERN(__imp__sub_825D8FA0);
REX_HOOK_RAW(sub_825D8FA0) {
  if (t_en_volumen_musica && t_extra_musica > 1.0) {
    ctx.f1.f64 = double(float(ctx.f1.f64 * t_extra_musica));
  }
  __imp__sub_825D8FA0(ctx, base);
}

// (nfsmw_actualizacion.cpp) The game is in its menus: it has asked for its first song (it is not the intro) and its
// state is 3 (6 = in a race). It only reads.
namespace nfsmw::musica_propia {
void PedirRefresco() {
  static std::atomic<int64_t> ultimo{-1000000};
  const int64_t ahora = MsMusica();
  if (ahora - ultimo.load(std::memory_order_relaxed) < 15000) return;
  ultimo.store(ahora, std::memory_order_relaxed);
  g_pedir_refresco.store(true, std::memory_order_release);
}

void CarpetaVinculada(const std::string& enlace) {
  g_sin_refresco.store(enlace != REXCVAR_GET(nfsmw_musica_mega), std::memory_order_release);
}

bool EnMenus() {
  if (!g_juego_pidio.load(std::memory_order_acquire)) return false;
  auto* memoria = rex::system::kernel_state() ? rex::system::kernel_state()->memory() : nullptr;
  if (!memoria) return false;
  uint32_t estado;
  std::memcpy(&estado, memoria->TranslateVirtual<const uint8_t*>(0x82A39AD8), 4);
  return __builtin_bswap32(estado) == 3;
}
}  // namespace nfsmw::musica_propia
