/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <chrono>

#include <rex/cvar.h>
#include <rex/kernel/xam/apps/xmp_app.h>

#include <random>

#include <rex/audio/audio_system.h>
#include <rex/audio/wma_player.h>
#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/runtime.h>
#include <rex/string.h>
#include <rex/system/xthread.h>
#include <rex/thread.h>

// pgr3-nx (2026-12-01): Project Gotham Racing 3 sets the playback client to the system (XMPSetPlaybackController,
// playback client 0) and then plays its radio as title playlists. On the console the system client only matters while
// the player plays music of their own from the Guide, which the port has none of: the title's playlist plays.
// pgr3-nx (2026-12-01): Project Gotham Racing 3 calls XMPSetVolume(0.0) once, as it takes the playback controller,
// then plays its title playlists (the front end's MP3, the radio's WMA), which the console plays audibly: a linear
// 0 there would mute music the game means to be heard. The player's gain is this value when it is 0 or more, the
// title's otherwise. A per-game choice (a base handoff: -1 there).
REXCVAR_DEFINE_DOUBLE(xmp_volume_override, -1.0, "Audio",
                      "pgr3-nx: the title playlist player's gain whatever XMPSetVolume says (PGR3 sets 0.0 and means its "
                      "music heard: 1.0 there). Below 0 (the default): the title's own volume");
REXCVAR_DEFINE_BOOL(xmp_title_over_system, true, "Audio",
                    "pgr3-nx: a title playlist plays even while the title set the system as the playback client (no "
                    "music of the player's own exists here). false: such a play is answered and not played, as before");
REXCVAR_DEFINE_BOOL(xmp_title_playback, true, "Audio",
                    "hexic2-nx (2026-11-04): the songs of a title playlist (XMPPlayTitlePlaylist) played by a host WMA decoder "
                    "(audio/wma_player.cpp): both Hexic games' music. Off: the playlist's state advances with no sound, as before");
// Port 492 (pgr3-nx's NAME.opus stand-ins, hardened 2026-12-02).
REXCVAR_DEFINE_BOOL(xmp_opus_standins, true, "Audio",
                    "pgr3-nx: a title playlist song's Ogg Opus stand-in NAME.opus beside it is played in its place. "
                    "false: the song's own file only, as before");

// Port 896 (upstream rexglue-sdk 3dcc18b, NCAAFootball14Recomp, via ncaa14-nx, 2026-12-07).
REXCVAR_DEFINE_BOOL(xmp_create_title_playlist_enumerator, true, "Audio",
                    "XMPCreateTitlePlaylistEnumerator (message 0x00070025: the XMP side of a title playlist enumerator, "
                    "built after XamCreateEnumeratorHandle) answers success: a host has no custom soundtrack, so the "
                    "enumerator is empty. false: the message is not handled, as before");

// Port 489 (hardened 2026-12-02): the title playlist player's gain in one place: xmp_volume_override when 0 or more,
// capped at 4 (+12 dB); below 0 or not a number, the title's own volume.
static float TitlePlaylistGain(float title_volume) {
  const double v = REXCVAR_GET(xmp_volume_override);
  return v >= 0.0 ? float(v < 4.0 ? v : 4.0) : title_volume;
}

// renut-ultimate (2026-11-16, port 143; tw2de_nx's, from nx-mod/rexglue-sdk-nx; ON at the user's word: "port the speed ups as on by default").
REXCVAR_DEFINE_BOOL(xmp_poll_throttle, true, "Kernel",
                    "tw2de_nx: the delay Xenia puts on XMPGetStatus (1 ms) and XMPGetPlaybackController (10 ms) from "
                    "any thread but the title's main one, kept only for a real tight loop: more than 8 calls from one "
                    "thread within 16 ms. A game that calls it from its loop a few times a frame on another thread "
                    "lost the delay every call (Halo 3: a third of its frame). false: the delay on every such call, "
                    "as before");

namespace {
// Port 143 (xmp_poll_throttle): the sleep only past kCallsPerWindow calls of this thread in a window.
void XmpPollDelay(std::chrono::milliseconds delay) {
  static const bool throttle = REXCVAR_GET(xmp_poll_throttle);
  if (throttle) {
    constexpr auto kWindow = std::chrono::milliseconds(16);
    constexpr uint32_t kCallsPerWindow = 8;
    thread_local std::chrono::steady_clock::time_point window_start;
    thread_local uint32_t calls = 0;
    const auto now = std::chrono::steady_clock::now();
    if (now - window_start >= kWindow) {
      window_start = now;
      calls = 0;
    }
    if (++calls <= kCallsPerWindow)
      return;
  }
  rex::thread::Sleep(delay);
}
}  // namespace

namespace rex {
namespace kernel {
namespace xam {
using namespace rex::system;
using namespace rex::system::xam;
namespace apps {
using namespace rex::system;

XmpApp::XmpApp(KernelState* kernel_state)
    : App(kernel_state, 0xFA),
      state_(State::kIdle),
      playback_client_(PlaybackClient::kTitle),
      playback_mode_(PlaybackMode::kUnknown),
      repeat_mode_(RepeatMode::kUnknown),
      unknown_flags_(0),
      volume_(1.0f),
      active_playlist_(nullptr),
      active_song_index_(0),
      next_playlist_handle_(1),
      next_song_handle_(1) {}

X_HRESULT XmpApp::XMPGetStatus(uint32_t state_ptr) {
  if (!XThread::GetCurrentThread()->main_thread()) {
    // Some stupid games will hammer this on a thread - induce a delay
    // here to keep from starving real threads.
    XmpPollDelay(std::chrono::milliseconds(1));  // port 143
  }

  REXKRNL_TRACE("XMPGetStatus({:08X})", state_ptr);
  memory::store_and_swap<uint32_t>(memory_->TranslateVirtual(state_ptr),
                                   static_cast<uint32_t>(state_));
  return X_E_SUCCESS;
}

X_HRESULT XmpApp::XMPCreateTitlePlaylist(uint32_t songs_ptr, uint32_t song_count,
                                         uint32_t playlist_name_ptr,
                                         const std::u16string& playlist_name, uint32_t flags,
                                         uint32_t out_song_handles, uint32_t out_playlist_handle) {
  REXKRNL_DEBUG(
      "XMPCreateTitlePlaylist({:08X}, {:08X}, {:08X}({}), {:08X}, {:08X}, "
      "{:08X})",
      songs_ptr, song_count, playlist_name_ptr, rex::string::to_utf8(playlist_name), flags,
      out_song_handles, out_playlist_handle);
  auto playlist = std::make_unique<Playlist>();
  playlist->handle = ++next_playlist_handle_;
  playlist->name = playlist_name;
  playlist->flags = flags;
  if (songs_ptr) {
    for (uint32_t i = 0; i < song_count; ++i) {
      auto song = std::make_unique<Song>();
      song->handle = ++next_song_handle_;
      uint8_t* song_base = memory_->TranslateVirtual(songs_ptr + (i * 36));
      song->file_path = memory::load_and_swap<std::u16string>(
          memory_->TranslateVirtual(memory::load_and_swap<uint32_t>(song_base + 0)));
      song->name = memory::load_and_swap<std::u16string>(
          memory_->TranslateVirtual(memory::load_and_swap<uint32_t>(song_base + 4)));
      song->artist = memory::load_and_swap<std::u16string>(
          memory_->TranslateVirtual(memory::load_and_swap<uint32_t>(song_base + 8)));
      song->album = memory::load_and_swap<std::u16string>(
          memory_->TranslateVirtual(memory::load_and_swap<uint32_t>(song_base + 12)));
      song->album_artist = memory::load_and_swap<std::u16string>(
          memory_->TranslateVirtual(memory::load_and_swap<uint32_t>(song_base + 16)));
      song->genre = memory::load_and_swap<std::u16string>(
          memory_->TranslateVirtual(memory::load_and_swap<uint32_t>(song_base + 20)));
      song->track_number = memory::load_and_swap<uint32_t>(song_base + 24);
      song->duration_ms = memory::load_and_swap<uint32_t>(song_base + 28);
      song->format = static_cast<Song::Format>(memory::load_and_swap<uint32_t>(song_base + 32));
      if (out_song_handles) {
        memory::store_and_swap<uint32_t>(memory_->TranslateVirtual(out_song_handles + (i * 4)),
                                         song->handle);
      }
      playlist->songs.emplace_back(std::move(song));
    }
  }
  if (out_playlist_handle) {
    memory::store_and_swap<uint32_t>(memory_->TranslateVirtual(out_playlist_handle),
                                     playlist->handle);
  }

  auto global_lock = global_critical_region_.Acquire();
  playlists_.insert({playlist->handle, playlist.get()});
  playlist.release();
  return X_E_SUCCESS;
}

X_HRESULT XmpApp::XMPDeleteTitlePlaylist(uint32_t playlist_handle) {
  REXKRNL_DEBUG("XMPDeleteTitlePlaylist({:08X})", playlist_handle);
  auto global_lock = global_critical_region_.Acquire();
  auto it = playlists_.find(playlist_handle);
  if (it == playlists_.end()) {
    REXKRNL_ERROR("Playlist {:08X} not found", playlist_handle);
    return X_E_NOTFOUND;
  }
  auto playlist = it->second;
  if (playlist == active_playlist_) {
    XMPStop(0);
  }
  playlists_.erase(it);
  delete playlist;
  return X_E_SUCCESS;
}

X_HRESULT XmpApp::XMPPlayTitlePlaylist(uint32_t playlist_handle, uint32_t song_handle) {
  REXKRNL_DEBUG("XMPPlayTitlePlaylist({:08X}, {:08X})", playlist_handle, song_handle);
  Playlist* playlist = nullptr;
  {
    auto global_lock = global_critical_region_.Acquire();
    auto it = playlists_.find(playlist_handle);
    if (it == playlists_.end()) {
      REXKRNL_ERROR("Playlist {:08X} not found", playlist_handle);
      return X_E_NOTFOUND;
    }
    playlist = it->second;
  }

  if (playback_client_ == PlaybackClient::kSystem && !REXCVAR_GET(xmp_title_over_system)) {
    REXKRNL_WARN("XMPPlayTitlePlaylist: System playback is enabled!");
    return X_E_SUCCESS;
  }

  // Start playlist. hexic2-nx (2026-11-04): the song asked for, or the first, and it is really played now.
  active_playlist_ = playlist;
  active_song_index_ = 0;
  if (song_handle) {
    for (size_t i = 0; i < playlist->songs.size(); ++i) {
      if (playlist->songs[i]->handle == song_handle) {
        active_song_index_ = static_cast<int>(i);
      }
    }
  }
  state_ = State::kPlaying;
  PlayActiveSong();
  OnStateChanged();
  kernel_state_->BroadcastNotification(kMsgPlaybackBehaviorChanged, 1);
  return X_E_SUCCESS;
}

X_HRESULT XmpApp::XMPContinue() {
  REXKRNL_DEBUG("XMPContinue()");
  if (state_ == State::kPaused) {
    state_ = State::kPlaying;
  }
  if (auto* player = Player()) {
    player->SetPaused(state_ == State::kPaused);
  }
  OnStateChanged();
  return X_E_SUCCESS;
}

X_HRESULT XmpApp::XMPStop(uint32_t unk) {
  assert_zero(unk);
  REXKRNL_DEBUG("XMPStop({:08X})", unk);
  active_playlist_ = nullptr;  // ?
  active_song_index_ = 0;
  state_ = State::kIdle;
  if (auto* player = Player()) {
    player->Stop();
  }
  OnStateChanged();
  return X_E_SUCCESS;
}

X_HRESULT XmpApp::XMPPause() {
  REXKRNL_DEBUG("XMPPause()");
  if (state_ == State::kPlaying) {
    state_ = State::kPaused;
  }
  if (auto* player = Player()) {
    player->SetPaused(state_ == State::kPaused);
  }
  OnStateChanged();
  return X_E_SUCCESS;
}

X_HRESULT XmpApp::XMPNext() {
  REXKRNL_DEBUG("XMPNext()");
  if (!active_playlist_ || active_playlist_->songs.empty()) {
    return X_E_NOTFOUND;
  }
  state_ = State::kPlaying;
  active_song_index_ = (active_song_index_ + 1) % active_playlist_->songs.size();
  PlayActiveSong();
  OnStateChanged();
  return X_E_SUCCESS;
}

X_HRESULT XmpApp::XMPPrevious() {
  REXKRNL_DEBUG("XMPPrevious()");
  if (!active_playlist_ || active_playlist_->songs.empty()) {
    return X_E_NOTFOUND;
  }
  state_ = State::kPlaying;
  if (!active_song_index_) {
    active_song_index_ = static_cast<int>(active_playlist_->songs.size()) - 1;
  } else {
    --active_song_index_;
  }
  PlayActiveSong();
  OnStateChanged();
  return X_E_SUCCESS;
}

void XmpApp::OnStateChanged() {
  kernel_state_->BroadcastNotification(kMsgStateChanged, static_cast<uint32_t>(state_));
}

// hexic2-nx (2026-11-04): the player, null with the key off or with no audio system.
rex::audio::WmaPlayer* XmpApp::Player() {
  if (!REXCVAR_GET(xmp_title_playback)) {
    return nullptr;
  }
  auto* audio = static_cast<rex::audio::AudioSystem*>(kernel_state_->emulator()->audio_system());
  return audio ? audio->wma_player() : nullptr;
}

void XmpApp::PlayActiveSong() {
  auto* player = Player();
  if (!player || !active_playlist_ || active_song_index_ >= static_cast<int>(active_playlist_->songs.size())) {
    return;
  }
  const std::string path = rex::string::to_utf8(active_playlist_->songs[active_song_index_]->file_path);
  // pgr3-nx (2026-12-01): an Ogg Opus stand-in NAME.opus beside the song
  // (tools/pgr3_music_opus.py: NAME.wma.opus, NAME.mp3.opus) is played in its place (the player knows it by "OggS");
  // the game only hands XMP the names its playlists list, so a game folder with the stand-ins can leave the songs out.
  rex::filesystem::Entry* entry =
      REXCVAR_GET(xmp_opus_standins) ? kernel_state_->file_system()->ResolvePath(path + ".opus") : nullptr;  // port 492
  if (!entry) {
    entry = kernel_state_->file_system()->ResolvePath(path);
  }
  rex::filesystem::File* opened = nullptr;
  if (!entry || XFAILED(entry->Open(rex::filesystem::FileAccess::kFileReadData, &opened)) || !opened) {
    REXKRNL_WARN("[xmp] {}: cannot open the song", path);
    return;
  }
  REXKRNL_INFO("[xmp] playing {} (song {} of {}, volume {:g}, playback mode {}, repeat mode {})", path, active_song_index_ + 1,
               active_playlist_->songs.size(), volume_, uint32_t(playback_mode_), uint32_t(repeat_mode_));
  std::shared_ptr<rex::filesystem::File> file(opened, [](rex::filesystem::File* f) { f->Destroy(); });
  player->SetVolume(TitlePlaylistGain(volume_));  // port 489
  player->SetPaused(state_ == State::kPaused);
  player->Play(
      [file](uint8_t* out, size_t size, uint64_t offset) -> size_t {
        size_t read = 0;
        return XSUCCEEDED(file->ReadSync(std::span<uint8_t>(out, size), size_t(offset), &read)) ? read : 0;
      },
      path, [this]() { OnSongEnded(); });
}

// On the player's thread. The XDK's values as far as known: playback mode 1 shuffles, repeat mode 1 stops after the last song.
void XmpApp::OnSongEnded() {
  auto global_lock = global_critical_region_.Acquire();
  if (!active_playlist_ || active_playlist_->songs.empty() || state_ == State::kIdle) {
    return;
  }
  const int count = static_cast<int>(active_playlist_->songs.size());
  if (uint32_t(repeat_mode_) == 1 && active_song_index_ + 1 >= count) {
    REXKRNL_INFO("[xmp] the playlist ended");
    active_playlist_ = nullptr;
    active_song_index_ = 0;
    state_ = State::kIdle;
    if (auto* player = Player()) {
      player->Stop();
    }
    OnStateChanged();
    return;
  }
  if (uint32_t(playback_mode_) == 1 && count > 1) {
    static std::minstd_rand random{std::random_device{}()};
    active_song_index_ = (active_song_index_ + 1 + static_cast<int>(random() % uint32_t(count - 1))) % count;
  } else {
    active_song_index_ = (active_song_index_ + 1) % count;
  }
  PlayActiveSong();
}

X_HRESULT XmpApp::DispatchMessageSync(uint32_t message, uint32_t buffer_ptr,
                                      uint32_t buffer_length) {
  // NOTE: buffer_length may be zero or valid.
  auto buffer = memory_->TranslateVirtual(buffer_ptr);
  switch (message) {
    case 0x00070002: {
      assert_true(!buffer_length || buffer_length == 12);
      uint32_t xmp_client = memory::load_and_swap<uint32_t>(buffer + 0);
      uint32_t storage_ptr = memory::load_and_swap<uint32_t>(buffer + 4);
      uint32_t song_handle = memory::load_and_swap<uint32_t>(buffer + 8);  // 0?
      uint32_t playlist_handle =
          memory::load_and_swap<uint32_t>(memory_->TranslateVirtual(storage_ptr));
      assert_true(xmp_client == 0x00000002);
      return XMPPlayTitlePlaylist(playlist_handle, song_handle);
    }
    case 0x00070003: {
      assert_true(!buffer_length || buffer_length == 4);
      uint32_t xmp_client = memory::load_and_swap<uint32_t>(buffer + 0);
      assert_true(xmp_client == 0x00000002);
      return XMPContinue();
    }
    case 0x00070004: {
      assert_true(!buffer_length || buffer_length == 8);
      uint32_t xmp_client = memory::load_and_swap<uint32_t>(buffer + 0);
      uint32_t unk = memory::load_and_swap<uint32_t>(buffer + 4);
      assert_true(xmp_client == 0x00000002);
      return XMPStop(unk);
    }
    case 0x00070005: {
      assert_true(!buffer_length || buffer_length == 4);
      uint32_t xmp_client = memory::load_and_swap<uint32_t>(buffer + 0);
      assert_true(xmp_client == 0x00000002);
      return XMPPause();
    }
    case 0x00070006: {
      assert_true(!buffer_length || buffer_length == 4);
      uint32_t xmp_client = memory::load_and_swap<uint32_t>(buffer + 0);
      assert_true(xmp_client == 0x00000002);
      return XMPNext();
    }
    case 0x00070007: {
      assert_true(!buffer_length || buffer_length == 4);
      uint32_t xmp_client = memory::load_and_swap<uint32_t>(buffer + 0);
      assert_true(xmp_client == 0x00000002);
      return XMPPrevious();
    }
    case 0x00070008: {
      assert_true(!buffer_length || buffer_length == 16);
      struct {
        rex::be<uint32_t> xmp_client;
        rex::be<uint32_t> playback_mode;
        rex::be<uint32_t> repeat_mode;
        rex::be<uint32_t> flags;
      }* args = memory_->TranslateVirtual<decltype(args)>(buffer_ptr);
      static_assert_size(decltype(*args), 16);

      assert_true(args->xmp_client == 0x00000002 || args->xmp_client == 0x00000000);
      REXKRNL_DEBUG("XMPSetPlaybackBehavior({:08X}, {:08X}, {:08X})", uint32_t(args->playback_mode),
                    uint32_t(args->repeat_mode), uint32_t(args->flags));
      playback_mode_ = static_cast<PlaybackMode>(uint32_t(args->playback_mode));
      repeat_mode_ = static_cast<RepeatMode>(uint32_t(args->repeat_mode));
      unknown_flags_ = args->flags;
      kernel_state_->BroadcastNotification(kMsgPlaybackBehaviorChanged, 0);
      return X_E_SUCCESS;
    }
    case 0x00070009: {
      assert_true(!buffer_length || buffer_length == 8);
      uint32_t xmp_client = memory::load_and_swap<uint32_t>(buffer + 0);
      uint32_t state_ptr = memory::load_and_swap<uint32_t>(buffer + 4);  // out ptr to 4b - expect 0
      assert_true(xmp_client == 0x00000002);
      return XMPGetStatus(state_ptr);
    }
    case 0x0007000B: {
      assert_true(!buffer_length || buffer_length == 8);
      struct {
        rex::be<uint32_t> xmp_client;
        rex::be<uint32_t> volume_ptr;
      }* args = memory_->TranslateVirtual<decltype(args)>(buffer_ptr);
      static_assert_size(decltype(*args), 8);

      assert_true(args->xmp_client == 0x00000002);
      REXKRNL_DEBUG("XMPGetVolume({:08X})", uint32_t(args->volume_ptr));
      memory::store_and_swap<float>(memory_->TranslateVirtual(args->volume_ptr), volume_);
      return X_E_SUCCESS;
    }
    case 0x0007000C: {
      assert_true(!buffer_length || buffer_length == 8);
      struct {
        rex::be<uint32_t> xmp_client;
        rex::be<float> value;
      }* args = memory_->TranslateVirtual<decltype(args)>(buffer_ptr);
      static_assert_size(decltype(*args), 8);

      assert_true(args->xmp_client == 0x00000002);
      REXKRNL_DEBUG("XMPSetVolume({:g})", float(args->value));
      volume_ = args->value;
      if (auto* player = Player()) {
        player->SetVolume(TitlePlaylistGain(volume_));  // port 489
      }
      return X_E_SUCCESS;
    }
    case 0x0007000D: {
      assert_true(!buffer_length || buffer_length == 36);
      struct {
        rex::be<uint32_t> xmp_client;
        rex::be<uint32_t> storage_ptr;
        rex::be<uint32_t> storage_size;
        rex::be<uint32_t> songs_ptr;
        rex::be<uint32_t> song_count;
        rex::be<uint32_t> playlist_name_ptr;
        rex::be<uint32_t> flags;
        rex::be<uint32_t> song_handles_ptr;
        rex::be<uint32_t> playlist_handle_ptr;
      }* args = memory_->TranslateVirtual<decltype(args)>(buffer_ptr);
      static_assert_size(decltype(*args), 36);

      memory::store_and_swap<uint32_t>(memory_->TranslateVirtual(args->playlist_handle_ptr),
                                       args->storage_ptr);
      assert_true(args->xmp_client == 0x00000002 || args->xmp_client == 0x00000000);
      std::u16string playlist_name;
      if (!args->playlist_name_ptr) {
        playlist_name = u"";
      } else {
        playlist_name = memory::load_and_swap<std::u16string>(
            memory_->TranslateVirtual(args->playlist_name_ptr));
      }
      // dummy_alloc_ptr is the result of a XamAlloc of storage_size.
      assert_true(uint32_t(args->storage_size) == 4 + uint32_t(args->song_count) * 128);
      return XMPCreateTitlePlaylist(args->songs_ptr, args->song_count, args->playlist_name_ptr,
                                    playlist_name, args->flags, args->song_handles_ptr,
                                    args->storage_ptr);
    }
    case 0x0007000E: {
      assert_true(!buffer_length || buffer_length == 12);
      struct {
        rex::be<uint32_t> xmp_client;
        rex::be<uint32_t> unk_ptr;  // 0
        rex::be<uint32_t> info_ptr;
      }* args = memory_->TranslateVirtual<decltype(args)>(buffer_ptr);
      static_assert_size(decltype(*args), 12);

      auto info = memory_->TranslateVirtual(args->info_ptr);
      assert_true(args->xmp_client == 0x00000002);
      assert_zero(args->unk_ptr);
      REXKRNL_ERROR("XMPGetInfo?({:08X}, {:08X})", uint32_t(args->unk_ptr),
                    uint32_t(args->info_ptr));
      if (!active_playlist_) {
        return X_E_FAIL;
      }
      auto& song = active_playlist_->songs[active_song_index_];
      memory::store_and_swap<uint32_t>(info + 0, song->handle);
      memory::store_and_swap<std::u16string>(info + 4 + 572 + 0, song->name);
      memory::store_and_swap<std::u16string>(info + 4 + 572 + 40, song->artist);
      memory::store_and_swap<std::u16string>(info + 4 + 572 + 80, song->album);
      memory::store_and_swap<std::u16string>(info + 4 + 572 + 120, song->album_artist);
      memory::store_and_swap<std::u16string>(info + 4 + 572 + 160, song->genre);
      memory::store_and_swap<uint32_t>(info + 4 + 572 + 200, song->track_number);
      memory::store_and_swap<uint32_t>(info + 4 + 572 + 204, song->duration_ms);
      memory::store_and_swap<uint32_t>(info + 4 + 572 + 208, static_cast<uint32_t>(song->format));
      return X_E_SUCCESS;
    }
    case 0x00070013: {
      assert_true(!buffer_length || buffer_length == 8);
      struct {
        rex::be<uint32_t> xmp_client;
        rex::be<uint32_t> storage_ptr;
      }* args = memory_->TranslateVirtual<decltype(args)>(buffer_ptr);
      static_assert_size(decltype(*args), 8);

      uint32_t playlist_handle =
          memory::load_and_swap<uint32_t>(memory_->TranslateVirtual(args->storage_ptr));
      assert_true(args->xmp_client == 0x00000002 || args->xmp_client == 0x00000000);
      return XMPDeleteTitlePlaylist(playlist_handle);
    }
    case 0x0007001A: {
      // XMPSetPlaybackController
      assert_true(!buffer_length || buffer_length == 12);
      struct {
        rex::be<uint32_t> xmp_client;
        rex::be<uint32_t> controller;
        rex::be<uint32_t> playback_client;
      }* args = memory_->TranslateVirtual<decltype(args)>(buffer_ptr);
      static_assert_size(decltype(*args), 12);

      assert_true((args->xmp_client == 0x00000002 && args->controller == 0x00000000) ||
                  (args->xmp_client == 0x00000000 && args->controller == 0x00000001));
      REXKRNL_DEBUG("XMPSetPlaybackController({:08X}, {:08X})", uint32_t(args->controller),
                    uint32_t(args->playback_client));

      playback_client_ = PlaybackClient(uint32_t(args->playback_client));
      kernel_state_->BroadcastNotification(kMsgPlaybackControllerChanged, !args->playback_client);
      return X_E_SUCCESS;
    }
    case 0x0007001B: {
      // XMPGetPlaybackController
      assert_true(!buffer_length || buffer_length == 12);
      struct {
        rex::be<uint32_t> xmp_client;
        rex::be<uint32_t> controller_ptr;
        rex::be<uint32_t> locked_ptr;
      }* args = memory_->TranslateVirtual<decltype(args)>(buffer_ptr);
      static_assert_size(decltype(*args), 12);

      assert_true(args->xmp_client == 0x00000002);
      REXKRNL_DEBUG("XMPGetPlaybackController({:08X}, {:08X}, {:08X})", uint32_t(args->xmp_client),
                    uint32_t(args->controller_ptr), uint32_t(args->locked_ptr));
      memory::store_and_swap<uint32_t>(memory_->TranslateVirtual(args->controller_ptr), 0);
      memory::store_and_swap<uint32_t>(memory_->TranslateVirtual(args->locked_ptr), 0);

      if (!XThread::GetCurrentThread()->main_thread()) {
        // Atrain spawns a thread 82437FD0 to call this in a tight loop forever.
        XmpPollDelay(std::chrono::milliseconds(10));  // port 143
      }

      return X_E_SUCCESS;
    }
    case 0x00070025: {
      // Port 896: XMPCreateTitlePlaylistEnumerator(xmp_client, unk_1, scratch_ptr): the XMP side of a title playlist
      // enumerator. The result is empty (see XamCreateEnumeratorHandle); the buffer is read for its three words only
      // when it is there and large enough, and a short or missing one is refused.
      static const bool enumerator_on = REXCVAR_GET(xmp_create_title_playlist_enumerator);
      if (!enumerator_on) {
        break;
      }
      struct {
        rex::be<uint32_t> xmp_client;
        rex::be<uint32_t> unk_1;
        rex::be<uint32_t> scratch_ptr;
      }* args = buffer_ptr ? memory_->TranslateVirtual<decltype(args)>(buffer_ptr) : nullptr;
      static_assert_size(decltype(*args), 12);
      if (!args || (buffer_length && buffer_length < 12)) {
        return X_E_INVALIDARG;
      }

      REXKRNL_DEBUG("XMPCreateTitlePlaylistEnumerator({:08X}, {:08X}, {:08X}) -> 0 entries",
                    uint32_t(args->xmp_client), uint32_t(args->unk_1), uint32_t(args->scratch_ptr));
      return X_E_SUCCESS;
    }
    case 0x00070029: {
      // XMPGetPlaybackBehavior
      assert_true(!buffer_length || buffer_length == 16);
      struct {
        rex::be<uint32_t> xmp_client;
        rex::be<uint32_t> playback_mode_ptr;
        rex::be<uint32_t> repeat_mode_ptr;
        rex::be<uint32_t> unk3_ptr;
      }* args = memory_->TranslateVirtual<decltype(args)>(buffer_ptr);
      static_assert_size(decltype(*args), 16);

      assert_true(args->xmp_client == 0x00000002 || args->xmp_client == 0x00000000);
      REXKRNL_DEBUG("XMPGetPlaybackBehavior({:08X}, {:08X}, {:08X})",
                    uint32_t(args->playback_mode_ptr), uint32_t(args->repeat_mode_ptr),
                    uint32_t(args->unk3_ptr));
      if (args->playback_mode_ptr) {
        memory::store_and_swap<uint32_t>(memory_->TranslateVirtual(args->playback_mode_ptr),
                                         static_cast<uint32_t>(playback_mode_));
      }
      if (args->repeat_mode_ptr) {
        memory::store_and_swap<uint32_t>(memory_->TranslateVirtual(args->repeat_mode_ptr),
                                         static_cast<uint32_t>(repeat_mode_));
      }
      if (args->unk3_ptr) {
        memory::store_and_swap<uint32_t>(memory_->TranslateVirtual(args->unk3_ptr), unknown_flags_);
      }
      return X_E_SUCCESS;
    }
    case 0x0007002E: {
      assert_true(!buffer_length || buffer_length == 12);
      // Query of size for XamAlloc - the result of the alloc is passed to
      // 0x0007000D.
      struct {
        rex::be<uint32_t> xmp_client;
        rex::be<uint32_t> song_count;
        rex::be<uint32_t> size_ptr;
      }* args = memory_->TranslateVirtual<decltype(args)>(buffer_ptr);
      static_assert_size(decltype(*args), 12);

      assert_true(args->xmp_client == 0x00000002 || args->xmp_client == 0x00000000);
      // We don't use the storage, so just fudge the number.
      memory::store_and_swap<uint32_t>(memory_->TranslateVirtual(args->size_ptr),
                                       4 + uint32_t(args->song_count) * 128);
      return X_E_SUCCESS;
    }
    case 0x0007003D: {
      // XMPCaptureOutput - not sure how this works :/
      REXKRNL_DEBUG("XMPCaptureOutput(...)");
      assert_always("XMP output not unimplemented");
      return X_E_FAIL;
    }
  }
  REXKRNL_ERROR(
      "Unimplemented XMP message app={:08X}, msg={:08X}, arg1={:08X}, "
      "arg2={:08X}",
      app_id(), message, buffer_ptr, buffer_length);
  return X_E_FAIL;
}

}  // namespace apps
}  // namespace xam
}  // namespace kernel
}  // namespace rex
