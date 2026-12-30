// Port 1120 (nfsmw-nx, evil_within-nx, dmc_devil-nx, mw3-nx; the thread after spacemarine-nx's, the safest of them,
// 2026-12-26; GPL-3.0-or-later): LSFG's shader cache made on the console, for a player who has put their own Lossless.dll
// on the SD card and has no cache from the web installer. On a thread of its own, one shader at a time through the
// device's uam thread (plume::Deko3DCompileCompute); the game goes on. See lsfg_prepare.h for the work itself.
#pragma once

#include <string>
#include <vector>

namespace renut::gpu::lsfg_console_cache {

struct Request {
  bool performance = true;
  bool asked = false;  // the player changed a row of the menu: tried again after a failure too
  std::vector<std::string> cache_directories;  // where a cache is read from: with one that reads there is nothing to do
  struct Place {
    std::string dll;        // a Lossless.dll there
    std::string directory;  // makes the cache here
  };
  std::vector<Place> places;    // in order: the first DLL that is there
  bool (*in_menu)() = nullptr;                 // the game stands in its menu: no rest between the compiles
  void (*ready)(bool performance) = nullptr;   // on the maker's thread: a cache for this network reads now
};

// Returns at once; one at a time (a request for the other mode, meanwhile, is taken after the one running).
void Start(Request request);
// The thread ended (at most a second; the compile in progress is not waited for). Before the device goes.
void Stop();

}  // namespace renut::gpu::lsfg_console_cache
