// pokersmash-nx (2026-11-25): the gamer picture by the player's name in a game's
// HUD (the Xbox 360's gamer tile, which XamReadTileToTexture gives: white in the SDK) from a Switch user's icon or an
// image file. renut-ultimate: both keys off by default (it changes a picture); a game turns gamer_picture_user on in
// its own toml (Poker Smash: 0).
//   gamer_picture_user   -1 off (the white square, the base's default), 0 the console's first user, 1-7 the next ones:
//                        the order of the console's user list (libnx accountListAllUsers). Switch only.
//   gamer_picture_file   an image file (PNG or JPEG, at most 4096 x 4096) used instead of a Switch user's icon; on the
//                        PC the only source.
//   Port 1033 (tekken6-nx, 2026-12-26): profile.png, profile.jpg or profile.jpeg beside the program comes next
//                        (gamer_picture_beside_exe): the player's own picture without a toml. A picture that cannot be
//                        read gives way to the next source; the middle square of one that is not square is used.
// The icon is the account service's JPEG (256 x 256), decoded by the SDK's stb_image (rex/ui/image_decode.h; port
// 1504: there was a second copy here) and scaled to the game's tile (64 x 64) by area averaging; made once (both keys are read at
// start). The SDK side is rex/system/xam/gamer_picture.h. Poker Smash's game-menu row (Settings: Gamer picture, the
// console's users by nickname) is not taken: game_menu.h's SetGameMenuRows is the one slot a game's own rows use, and
// the row's text has no translations.
#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/logging.h>
#include <rex/system/xam/gamer_picture.h>
#include <rex/ui/image_decode.h>  // port 1504

#include "gamer_picture_rule.h"  // port 1033

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#if REX_PLATFORM_SWITCH
#include <switch.h>
#endif

REXCVAR_DEFINE_INT32(gamer_picture_user, -1, "Profile",
                     "The gamer picture by the player's name in a game (the Xbox 360's gamer tile): a Switch user's "
                     "icon. -1 off (the white square, the base's default), 0 the console's first user, 1-7 the next "
                     "ones (the console's user list). Read at start")
    .range(-1, 7)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_STRING(gamer_picture_file, "", "Profile",
                      "An image file (PNG or JPEG, at most 4096 x 4096) for the gamer picture in place of a Switch "
                      "user's icon (on the PC the only source); empty: none. Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(gamer_picture_beside_exe, true, "Profile",
                    "profile.png, profile.jpg or profile.jpeg beside the program is the gamer picture when there is one (after "
                    "gamer_picture_file, before a Switch user's icon). false: not looked for, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace {

constexpr int kMaxSide = 4096;  // a picture's header can name any size: nothing larger is decoded

struct Picture {
  int width = 0, height = 0;
  std::vector<uint8_t> rgba;  // width x height x 4
};

bool Decode(const std::vector<uint8_t>& bytes, Picture& out) {
  if (bytes.empty() || bytes.size() > size_t(16) << 20)
    return false;
  return rex::ui::DecodePictureRGBA(bytes.data(), bytes.size(), kMaxSide, out.width, out.height, out.rgba);
}

bool ReadFile(const std::string& path, std::vector<uint8_t>& bytes) {
  FILE* f = std::fopen(path.c_str(), "rb");
  if (!f)
    return false;
  bool ok = std::fseek(f, 0, SEEK_END) == 0;
  const long size = ok ? std::ftell(f) : -1;
  ok = ok && size > 0 && size < (16 << 20) && std::fseek(f, 0, SEEK_SET) == 0;
  if (ok) {
    bytes.resize(size_t(size));
    ok = std::fread(bytes.data(), 1, bytes.size(), f) == bytes.size();
  }
  std::fclose(f);
  return ok;
}

#if REX_PLATFORM_SWITCH
// The icon of the console's index-th user (its JPEG) and the user's nickname, or false.
bool SwitchUserIcon(int index, std::vector<uint8_t>& jpeg, std::string& nickname) {
  if (R_FAILED(accountInitialize(AccountServiceType_Application)))
    return false;
  bool ok = false;
  AccountUid uids[ACC_USER_LIST_SIZE] = {};
  s32 total = 0;
  if (R_SUCCEEDED(accountListAllUsers(uids, ACC_USER_LIST_SIZE, &total)) && index >= 0 && index < total &&
      index < ACC_USER_LIST_SIZE) {
    AccountProfile profile;
    if (R_SUCCEEDED(accountGetProfile(&profile, uids[index]))) {
      AccountProfileBase base = {};
      if (R_SUCCEEDED(accountProfileGet(&profile, nullptr, &base)))
        nickname.assign(base.nickname, strnlen(base.nickname, sizeof(base.nickname)));
      u32 size = 0;
      if (R_SUCCEEDED(accountProfileGetImageSize(&profile, &size)) && size > 0 && size < (1u << 20)) {
        jpeg.resize(size);
        u32 got = 0;
        ok = R_SUCCEEDED(accountProfileLoadImage(&profile, jpeg.data(), jpeg.size(), &got)) && got > 0 &&
             got <= size;
        jpeg.resize(ok ? got : 0);
      }
      accountProfileClose(&profile);
    }
  }
  accountExit();
  return ok;
}
#endif

// The picture the keys name, made once (the first time a game reads a gamer tile).
const Picture& CurrentPicture() {
  static const Picture picture = [] {
    Picture p;
    std::vector<uint8_t> bytes;
    // Port 1033 (tekken6-nx): the first source that gives a picture.
    const auto take = [&](bool read, const std::string& what) {
      if (!read || !Decode(bytes, p)) {
        REXLOG_WARN("[gamer picture] {}: no picture (PNG or JPEG, at most {} x {})", what, kMaxSide, kMaxSide);
        p = Picture{};
        return false;
      }
      REXLOG_INFO("[gamer picture] {}: {}x{}", what, p.width, p.height);
      renut::CropToSquare(p.width, p.height, p.rgba);
      return true;
    };
    if (const std::string file = REXCVAR_GET(gamer_picture_file);
        !file.empty() && take(ReadFile(file, bytes), "file " + file))
      return p;
    if (REXCVAR_GET(gamer_picture_beside_exe)) {
      for (const char* name : {"profile.png", "profile.jpg", "profile.jpeg"}) {
        if (ReadFile((rex::filesystem::GetExecutableFolder() / name).string(), bytes) && take(true, name))
          return p;
      }
    }
    if (const int user = REXCVAR_GET(gamer_picture_user); user >= 0) {
#if REX_PLATFORM_SWITCH
      std::string nickname;
      const bool read = SwitchUserIcon(user, bytes, nickname);
      take(read, "the console's user " + std::to_string(user));
#endif
    }
    return p;
  }();
  return picture;
}

// rex/system/xam/gamer_picture.h: the picture scaled to the tile by area averaging (each tile pixel the mean of the
// source pixels it covers), as 0xAARRGGBB.
bool Provide(uint32_t width, uint32_t height, std::vector<uint32_t>& argb) {
  const Picture& p = CurrentPicture();
  if (p.rgba.empty() || !width || !height || width > 4096 || height > 4096)
    return false;
  argb.assign(size_t(width) * height, 0xFFFFFFFFu);
  for (uint32_t y = 0; y < height; ++y) {
    const int y0 = int(uint64_t(y) * uint64_t(p.height) / height);
    const int y1 = std::max(y0 + 1, int(uint64_t(y + 1) * uint64_t(p.height) / height));
    for (uint32_t x = 0; x < width; ++x) {
      const int x0 = int(uint64_t(x) * uint64_t(p.width) / width);
      const int x1 = std::max(x0 + 1, int(uint64_t(x + 1) * uint64_t(p.width) / width));
      uint64_t sum[4] = {0, 0, 0, 0}, n = 0;
      for (int sy = y0; sy < y1 && sy < p.height; ++sy)
        for (int sx = x0; sx < x1 && sx < p.width; ++sx) {
          const uint8_t* s = &p.rgba[(size_t(sy) * p.width + sx) * 4];
          for (int c = 0; c < 4; ++c)
            sum[c] += s[c];
          ++n;
        }
      if (!n)
        continue;
      const uint32_t r = uint32_t(sum[0] / n), g = uint32_t(sum[1] / n), b = uint32_t(sum[2] / n),
                     a = uint32_t(sum[3] / n);
      argb[size_t(y) * width + x] = (a << 24) | (r << 16) | (g << 8) | b;
    }
  }
  return true;
}

struct Register {
  Register() { rex::system::xam::SetGamerPictureProvider(&Provide); }
} g_register;

}  // namespace
