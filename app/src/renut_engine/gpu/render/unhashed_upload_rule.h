// Port 1734 (memory round 3, 2026-12-27; renut_unhashed_uploads): when a CPU-written linear texture goes up without its bytes
// hashed first. The hash only decides whether to upload. It decides nothing after an unlock (the texture goes up whatever it
// says) and has one answer for a texture that was another one at each of its last checks (a movie's picture, new in every
// second frame of the game). It reads the whole texture once before the upload reads it again, and once more at the next
// check: a page counts as written for one interval after the write was found (render/draw.cpp PagesClean).
//
// Such an upload gets a name of its own in place of the hash (never one given before; a hash is equal to it as seldom as
// two hashes are), which stands from the interval its bytes are read in: nothing written since then, and the image holds
// what the memory holds. Anything written later is hashed, or goes up, and no hash is the name: the texture goes up.
// So an upload can be one too many (the same bytes written again), never one too few.
//
// No engine headers: tools/tests/unhashed_upload_test.cpp runs textures.cpp's own functions with it.
#pragma once

#include <cstdint>

namespace renut::gpu {

struct UnhashedUploads {
  static constexpr uint8_t kRun = 3;     // checks in a row that found other bytes, before the next go unhashed
  static constexpr uint8_t kEvery = 32;  // uploads without a hash before the bytes are looked at again

  uint8_t run = 0;    // the last checks of written pages whose hash was not the one before
  uint8_t since = 0;  // uploads of a texture that always changes, since two hashes were last compared
  bool known = false;       // content_hash is a hash (else an upload's name: nothing to compare with)
  bool rows_again = false;  // port 1735: only its written rows went up, and count as written once more

  bool Due() const { return run >= kRun && since < kEvery; }
  // A hash was taken of a texture with written pages; 'other': it is not the one before. 'echo': nothing was written since
  // the upload read it, the pages only count as written still: no news about how the texture changes.
  void Hashed(bool other, bool echo) {
    if (known && !echo) {
      run = !other ? uint8_t(0) : run < kRun ? uint8_t(run + 1) : kRun;
      since = 0;
    }
    known = true;
  }
  void WentUnhashed() {
    known = false;
    if (since < kEvery)
      ++since;
  }
};

// The name of upload 'n' (from 1): another for every n (an odd factor), and never 0.
constexpr uint64_t UnhashedName(uint64_t n) { return n * 0x9E3779B97F4A7C15ull; }

}  // namespace renut::gpu
