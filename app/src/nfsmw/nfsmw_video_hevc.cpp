// nfsmw-nx (2026-12-05, step 8: the movies to H.265): the movies the installer re-encoded (each WMV3 frame replaced by
// an H.265 access unit inside the same ASF file, as culdcept-nx's tools/hevc_movie.py writes it) decoded by nxvideo
// (tools/switch/nxvideo: NVDEC) at the XDK's XMedia WMV9 wrapper, above the game's WMV9 decoder (DecodeData,
// sub_827312C0), so the game's picture-header parser never sees H.265 bytes.
//
// Adapted from renut_nx_ultimate_base's app/src/cpu/katamari_wmv_ffmpeg.cpp (itself vivapinata-nx's, banjo-nx's and
// culdcept-nx's; credit all of them), H.265 path only. NFSMW links the same wrapper build: the functions lie at
// Katamari's / Culdcept's distances from GetData, the interface filler sub_82720E08 stores them into C at +4 / +8 /
// +12 / +16 / +40, and the layout is the same (C+32 V; V+32 width, +36 height, +68 the WMV9 decoder, +72 pts, +84 / +88
// the sequence header, +108 the frame's I420 size; status 0 OK, 9 no more output, GetData's last chunk 10):
//   decode      sub_82720868 (GetData +0x3C8)    get output  sub_827208C8 (+0x428)
//   flush       sub_82720760 (+0x2C0)            destroy     sub_827207B8 (+0x318)
//   GetData     sub_827204A0                     status      sub_827203C8 (-0xD8)
// (docs/nfsmw-ultimate-notes.md, step 8.)
//
// What is left to the 287's path: a movie that is not H.265 (decided once per movie, at its first decode call, from the
// file: the movie the game read last, NfsmwUltimoWmvLeido, its first video object read by the app's ASF reader, and
// whether it starts like an H.265 access unit) goes through every original function untouched, so the WMV3 movies keep
// nfsmw_video_nativo.cpp's FFmpeg path byte for byte. So does everything when nfsmw_video_hevc is false, and everything
// on builds without nxvideo (the PC).
#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <fmt/format.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "nfsmw_store_cards.h"
#include "nfsmw_video_wmv3.h"

#if RENUT_NXVIDEO
#include <switch.h>  // svcGetThreadPriority / svcSetThreadPriority

#include "nxvideo.h"
#endif

namespace rex::kernel::xboxkrnl {
std::string NfsmwUltimoWmvLeido();  // the SDK's xboxkrnl_io.cpp: the last .wmv movie the game read
}  // namespace rex::kernel::xboxkrnl

REXCVAR_DEFINE_BOOL(nfsmw_video_hevc, true, "NFSMW",
                    "Cinematicas: las peliculas que el instalador paso a H.265 se descodifican con nxvideo (NVDEC de la "
                    "Switch). false: todo por las funciones originales (el camino WMV3 de siempre)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_EXTERN(__imp__sub_82720868);  // decode (C, u32* pcb)
REX_EXTERN(__imp__sub_827208C8);  // get output (C, buf, size, u32* pcb, u32*, u64* pts, u32* flag)
REX_EXTERN(__imp__sub_82720760);  // flush (C)
REX_EXTERN(__imp__sub_827207B8);  // destroy (C)
REX_EXTERN(__imp__sub_827204A0);  // GetData (C, offset, u8** p, min, u32* n, u32* not_end)
REX_EXTERN(__imp__sub_827203C8);  // the decoder's status to an HRESULT

#if RENUT_NXVIDEO
namespace {

uint32_t Ld32(const uint8_t* base, uint32_t va) {
  uint32_t v;
  std::memcpy(&v, base + va, 4);
  return __builtin_bswap32(v);
}
uint64_t Ld64(const uint8_t* base, uint32_t va) {
  uint64_t v;
  std::memcpy(&v, base + va, 8);
  return __builtin_bswap64(v);
}
void St32(uint8_t* base, uint32_t va, uint32_t v) {
  if (!va) return;
  v = __builtin_bswap32(v);
  std::memcpy(base + va, &v, 4);
  NFSMW_STORE_CARDS_HOST(base + va, 4);
}
void St64(uint8_t* base, uint32_t va, uint64_t v) {
  if (!va) return;
  v = __builtin_bswap64(v);
  std::memcpy(base + va, &v, 8);
  NFSMW_STORE_CARDS_HOST(base + va, 8);
}

constexpr uint32_t kV = 32;          // C+32: the wrapper V
constexpr uint32_t kWidth = 32;      // V+32
constexpr uint32_t kHeight = 36;     // V+36
constexpr uint32_t kPts = 72;        // V+72 (u64)
constexpr uint32_t kFrameSize = 108; // V+108: width * height * 3 / 2
constexpr uint32_t kStatusOk = 0, kStatusNoMoreOutput = 9;
constexpr int kDecodePriority = 0x2C;  // the thread's priority around nxv_decode (the base's; the game's threads 0x3B)

struct Movie {
  std::mutex mutex;
  bool decided = false;  // the first decode call looked at the movie's file
  bool hevc = false;     // its video is H.265: these hooks play it
  std::string path;
  NxvDecoder* nxv = nullptr;
  NxvPicture pic{};
  bool have = false;            // a picture decoded and not yet taken by get output
  std::vector<uint8_t> bytes;   // this frame's
  uint64_t frames = 0, decoded = 0, failed = 0;
  double nxv_ms = 0.0, copy_ms = 0.0;  // since the last log line
  uint64_t timed = 0;
  std::chrono::steady_clock::time_point since{};
};

std::mutex g_movies_mutex;
std::unordered_map<uint32_t, Movie*> g_movies;  // by the guest codec's address

Movie& MovieFor(uint32_t c) {
  std::lock_guard lock(g_movies_mutex);
  Movie*& m = g_movies[c];
  if (!m) m = new Movie();
  return *m;
}

// An H.265 access unit in Annex B: a start code, then a VPS (32), SPS (33), PPS (34) or access unit delimiter (35). A
// WMV3 frame (simple / main profile) carries no start codes. (Katamari's LooksHevc.)
bool LooksHevc(const std::vector<uint8_t>& b) {
  size_t i = 0;
  if (b.size() >= 6 && b[0] == 0 && b[1] == 0 && b[2] == 0 && b[3] == 1)
    i = 4;
  else if (b.size() >= 5 && b[0] == 0 && b[1] == 0 && b[2] == 1)
    i = 3;
  else
    return false;
  const uint8_t type = (b[i] >> 1) & 0x3F;
  return (b[i] & 0x80) == 0 && type >= 32 && type <= 35 && b[i + 1] == 1;  // forbidden bit 0, layer 0, temporal id 1
}

// Once per movie, at its first decode call: H.265 or not, from the file (nothing taken from the game's stream, so a
// WMV3 movie's first frame still goes to the game's decoder as before). On H.265, nxvideo is opened.
void Decide(Movie& m, const uint8_t* base, uint32_t c, uint32_t v) {
  m.decided = true;
  m.hevc = false;
  m.path = rex::kernel::xboxkrnl::NfsmwUltimoWmvLeido();
  std::vector<uint8_t> first;
  if (m.path.empty() || !nfsmw::video_wmv3::PeliculaWmv::PrimerFotogramaComprimido(m.path, first) ||
      !LooksHevc(first)) {
    return;
  }
  m.hevc = true;
  const int w = int(Ld32(base, v + kWidth)), h = int(Ld32(base, v + kHeight));
  char why[160] = {};
  nxv_options(1, 1, 0, nullptr);  // NVDEC and the VIC at their maximum clocks, the VIC's copy, no verify
  m.nxv = nxv_open(NXV_HEVC, nullptr, 0, w, h, 1, why, sizeof(why));
  REXLOG_INFO("[video_hevc] {:08X}: '{}' es H.265 ({}x{}): {}", c, m.path, w, h,
              m.nxv ? why : "nxvideo no se ha abierto: no se vera la imagen");
}

// The frame's chunks through the guest's GetData (C, 0, &p, 4, &n, &not_end) until its last, as the guest's decoder
// takes them: the pts (V+72) and the payload's release stay the guest's. Out-arguments in a scratch area below the stack.
// (Katamari's TakeFrame, with the stack back chain stored as nfsmw_video_nativo.cpp's CompletarFotograma does.)
void TakeFrame(PPCContext& ctx, uint8_t* base, uint32_t c, std::vector<uint8_t>& bytes) {
  bytes.clear();
  const uint64_t r1 = ctx.r1.u64;
  const uint64_t lr = ctx.lr;
  const uint32_t frame = ctx.r1.u32 - 128;
  const uint32_t p_out = frame + 80, n_out = frame + 84, end_out = frame + 88;
  St32(base, frame, ctx.r1.u32);
  for (int i = 0; i < 4096; ++i) {
    St32(base, p_out, 0);
    St32(base, n_out, 0);
    ctx.r1.u64 = frame;
    ctx.r3.u64 = c;
    ctx.r4.u64 = 0;
    ctx.r5.u64 = p_out;
    ctx.r6.u64 = 4;
    ctx.r7.u64 = n_out;
    ctx.r8.u64 = end_out;
    __imp__sub_827204A0(ctx, base);
    const uint32_t status = ctx.r3.u32;
    const uint32_t p = Ld32(base, p_out), n = Ld32(base, n_out), not_end = Ld32(base, end_out);
    if (p && n && bytes.size() + n <= (16u << 20)) bytes.insert(bytes.end(), base + p, base + p + n);
    if ((status != 0 && status != 10) || !n || !not_end) break;
  }
  ctx.r1.u64 = r1;
  ctx.lr = lr;
}

// nxvideo's picture (YUV420P, or NV12 from NVDEC) into the player's I420 buffer: Y pitch W, then U and V pitch W / 2.
void WriteI420Nxv(const NxvPicture& p, uint8_t* base, uint32_t buf, uint32_t w, uint32_t h) {
  const uint32_t fw = std::min<uint32_t>(w, uint32_t(p.width)), fh = std::min<uint32_t>(h, uint32_t(p.height));
  const uint32_t y_plane = buf, u_plane = buf + w * h, v_plane = buf + w * h + (w / 2) * (h / 2);
  for (uint32_t y = 0; y < fh; ++y)
    std::memcpy(base + y_plane + y * w, p.data[0] + size_t(y) * size_t(p.linesize[0]), fw);
  if (p.nv12) {
    for (uint32_t y = 0; y < fh / 2; ++y) {
      const uint8_t* uv = p.data[1] + size_t(y) * size_t(p.linesize[1]);
      uint8_t* u = base + u_plane + y * (w / 2);
      uint8_t* vv = base + v_plane + y * (w / 2);
      for (uint32_t x = 0; x < fw / 2; ++x) {
        u[x] = uv[2 * x];
        vv[x] = uv[2 * x + 1];
      }
    }
  } else {
    for (uint32_t y = 0; y < fh / 2; ++y) {
      std::memcpy(base + u_plane + y * (w / 2), p.data[1] + size_t(y) * size_t(p.linesize[1]), fw / 2);
      std::memcpy(base + v_plane + y * (w / 2), p.data[2] + size_t(y) * size_t(p.linesize[2]), fw / 2);
    }
  }
  NFSMW_STORE_CARDS_HOST(base + buf, size_t(w) * h * 3 / 2);
}

// One frame's bytes through nxvideo, at kDecodePriority (the game's thread waits on NVDEC: at 0x3B it would wait for a
// core behind the game's other threads once woken; katamari_movie_decode_priority's note).
void Decode(Movie& m) {
  m.have = false;
  ++m.frames;
  s32 own = 0;
  const bool raised = R_SUCCEEDED(svcGetThreadPriority(&own, CUR_THREAD_HANDLE)) && own > kDecodePriority &&
                      R_SUCCEEDED(svcSetThreadPriority(CUR_THREAD_HANDLE, u32(kDecodePriority)));
  const auto t0 = std::chrono::steady_clock::now();
  const int r = m.nxv ? nxv_decode(m.nxv, m.bytes.data(), int(m.bytes.size()), &m.pic) : -1;
  m.nxv_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  if (raised) svcSetThreadPriority(CUR_THREAD_HANDLE, u32(own));
  m.have = r == 1;
  if (m.have)
    ++m.decoded;
  else if (++m.failed <= 8)
    REXLOG_WARN("[video_hevc] nxvideo no ha dado imagen para el fotograma {} de '{}' ({} bytes)", m.frames, m.path,
                m.bytes.size());
}

// Every 10 s: frames and the mean time in nxv_decode and in the copy.
void TimeLine(Movie& m, uint32_t c) {
  const auto now = std::chrono::steady_clock::now();
  ++m.timed;
  if (m.since.time_since_epoch().count() == 0) m.since = now;
  if (now - m.since < std::chrono::seconds(10)) return;
  REXLOG_INFO("[video_hevc] {:08X} '{}': {} fotogramas en {:.1f} s; nxv_decode {:.2f} ms y copia {:.2f} ms de media; "
              "{} descodificados y {} sin imagen en total",
              c, m.path, m.timed, std::chrono::duration<double>(now - m.since).count(), m.nxv_ms / double(m.timed),
              m.copy_ms / double(m.timed), m.decoded, m.failed);
  m.nxv_ms = m.copy_ms = 0.0;
  m.timed = 0;
  m.since = now;
}

}  // namespace
#endif  // RENUT_NXVIDEO

// Decode: one frame.
REX_HOOK_RAW(sub_82720868) {
#if RENUT_NXVIDEO
  if (REXCVAR_GET(nfsmw_video_hevc)) {
    const uint32_t c = ctx.r3.u32, pcb = ctx.r4.u32;
    const uint32_t v = Ld32(base, c + kV);
    Movie& m = MovieFor(c);
    std::unique_lock lock(m.mutex);
    if (!m.decided) Decide(m, base, c, v);
    if (m.hevc) {
      TakeFrame(ctx, base, c, m.bytes);
      if (!m.bytes.empty()) {
        Decode(m);
        St32(base, pcb, m.have ? Ld32(base, v + kFrameSize) : 0);
        ctx.r3.u64 = m.have ? kStatusOk : kStatusNoMoreOutput;
        __imp__sub_827203C8(ctx, base);
        return;
      }
      // Nothing more in the stream: the game's decoder answers as it would (it finds no bytes either).
      lock.unlock();
      ctx.r3.u64 = c;
      ctx.r4.u64 = pcb;
    }
  }
#endif
  __imp__sub_82720868(ctx, base);
}

// Get output: the decoded frame into the player's buffer (I420).
REX_HOOK_RAW(sub_827208C8) {
#if RENUT_NXVIDEO
  if (REXCVAR_GET(nfsmw_video_hevc)) {
    const uint32_t c = ctx.r3.u32, buf = ctx.r4.u32, size = ctx.r5.u32, pcb = ctx.r6.u32, p7 = ctx.r7.u32,
                   pts = ctx.r8.u32, flag = ctx.r9.u32;
    Movie& m = MovieFor(c);
    std::unique_lock lock(m.mutex);
    if (m.decided && m.hevc) {
      const uint32_t v = Ld32(base, c + kV);
      const uint32_t w = Ld32(base, v + kWidth), h = Ld32(base, v + kHeight);
      const uint32_t frame_size = Ld32(base, v + kFrameSize);
      if (frame_size > size || (h & 1)) {  // as the game's: E_ too small / odd height
        ctx.r3.u64 = 0x80500006u;
        return;
      }
      uint32_t status = kStatusNoMoreOutput;
      if (m.have) {
        const auto t0 = std::chrono::steady_clock::now();
        WriteI420Nxv(m.pic, base, buf, w, h);
        m.copy_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        St32(base, pcb, frame_size);
        status = kStatusOk;
        TimeLine(m, c);
      } else {
        St32(base, pcb, 0);
      }
      St32(base, p7, 0);
      m.have = false;
      St64(base, pts, Ld64(base, v + kPts));
      St32(base, flag, 1);
      ctx.r3.u64 = status;
      __imp__sub_827203C8(ctx, base);
      return;
    }
  }
#endif
  __imp__sub_827208C8(ctx, base);
}

// Flush (a seek, a stop): nxvideo's references go too, then the game's flush as always.
REX_HOOK_RAW(sub_82720760) {
#if RENUT_NXVIDEO
  if (REXCVAR_GET(nfsmw_video_hevc)) {
    Movie& m = MovieFor(ctx.r3.u32);
    std::lock_guard lock(m.mutex);
    if (m.decided && m.hevc) {
      if (m.nxv) nxv_flush(m.nxv);
      m.have = false;
    }
  }
#endif
  __imp__sub_82720760(ctx, base);
}

// Destroy: the movie's nxvideo decoder closed and the movie forgotten (the next movie's codec may take the same
// address and is decided again), then the game's destroy as always.
REX_HOOK_RAW(sub_827207B8) {
#if RENUT_NXVIDEO
  if (REXCVAR_GET(nfsmw_video_hevc)) {
    const uint32_t c = ctx.r3.u32;
    Movie& m = MovieFor(c);
    std::lock_guard lock(m.mutex);
    if (m.decided && m.hevc) {
      REXLOG_INFO("[video_hevc] {:08X}: fin de '{}' (H.265, {}): {} fotogramas, {} descodificados, {} sin imagen", c,
                  m.path, m.nxv && nxv_is_hw(m.nxv) ? "NVDEC" : "nxvideo por software", m.frames, m.decoded,
                  m.failed);
    }
    if (m.nxv) nxv_close(m.nxv);
    m.nxv = nullptr;
    m.decided = m.hevc = m.have = false;
    m.path.clear();
    m.bytes.clear();
    m.frames = m.decoded = m.failed = m.timed = 0;
    m.nxv_ms = m.copy_ms = 0.0;
    m.since = {};
  }
#endif
  __imp__sub_827207B8(ctx, base);
}
