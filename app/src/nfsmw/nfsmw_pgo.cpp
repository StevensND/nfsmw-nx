// nfsmw - profile dump of the instrumented build for PGO.
//
// Only compiled with NFSMW_PGO=generar (CMakeLists.txt). For each object, GCC embeds in the executable the
// path NFSMW_PGO_DIR\CMakeFiles#...#fichero.gcda (NFSMW_PGO_DIR is the profile folder pgo/<edition> as a
// Windows path on the PC that compiles). That cannot be opened on the Switch, so the fopen --wrap redirects
// it to sdmc:/switch/nfsmw/pgo/CMakeFiles#...#fichero.gcda.
//
// The Switch does not always close the program cleanly (the HOME menu kills it), so the profile cannot be
// left for exit: a thread dumps it every 3 minutes and resets the counters. libgcov adds to whatever each
// .gcda already holds, so several dumps give the total for the run.
#if defined(NFSMW_PGO_GENERAR) && defined(__SWITCH__)

#include <switch.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <sys/stat.h>

extern "C" {
FILE* __real_fopen(const char* ruta, const char* modo);
void __gcov_dump(void);
void __gcov_reset(void);
// libnx fills them (argv.c) before the constructors and does not declare them in its headers.
extern int __system_argc;
extern char** __system_argv;
}

namespace {
/*
 * THE PROFILE'S FOLDER, BESIDE THE NRO. It comes from argv[0] (like the logs, switch_crash_hooks.c) and is made if
 * missing: <NRO folder>/pgo/. With a folder that does not exist each .gcda fails to open (libgcov writes
 * "profiling:...:Skip" in rex_stderr.log) and nothing is saved.
 */
const std::string& CarpetaPgo() {
  static const std::string carpeta = [] {
    std::string base = "sdmc:/switch/nfsmw-nx/";
    if (__system_argc >= 1 && __system_argv && __system_argv[0]) {
      const std::string nro = __system_argv[0];
      const size_t barra = nro.rfind('/');
      if (barra != std::string::npos) {
        base = (nro.find(':') == std::string::npos ? "sdmc:" : "") + nro.substr(0, barra + 1);
      }
    }
    mkdir(base.c_str(), 0777);  // just in case; if it exists this does nothing
    const std::string pgo = base + "pgo";
    mkdir(pgo.c_str(), 0777);
    return pgo + "/";
  }();
  return carpeta;
}
}  // namespace

extern "C" {

FILE* __wrap_fopen(const char* ruta, const char* modo) {
  static constexpr char kPrefijo[] = "D:/pgo";
  if (ruta && std::strncmp(ruta, kPrefijo, sizeof(kPrefijo) - 1) == 0) {
    const char* resto = ruta + sizeof(kPrefijo) - 1;
    while (*resto == '\\' || *resto == '/') {
      ++resto;
    }
    std::string nueva = CarpetaPgo();
    for (; *resto; ++resto) {
      nueva += (*resto == '\\') ? '/' : *resto;
    }
    return __real_fopen(nueva.c_str(), modo);
  }
  return __real_fopen(ruta, modo);
}
}

namespace {
Thread g_hilo_pgo;

void HiloPgo(void*) {
  for (int volcado = 1;; ++volcado) {
    svcSleepThread(30LL * 1000 * 1000 * 1000);  // every 30 s. Not less: each dump takes 9-18 s on the SD card
    mkdir(CarpetaPgo().c_str(), 0777);  // in case it was deleted with the game open
    const u64 antes = armGetSystemTick();
    __gcov_dump();
    __gcov_reset();
    const double ms = double(armTicksToNs(armGetSystemTick() - antes)) / 1e6;
    if (FILE* f = __real_fopen((CarpetaPgo() + "volcados.txt").c_str(), "a")) {
      std::fprintf(f, "volcado %d: %.0f ms\n", volcado, ms);
      std::fclose(f);
    }
  }
}

__attribute__((constructor)) void IniciarPgo() {
  (void)CarpetaPgo();  // makes the folder at the start, so it shows on the SD card even if the game closes before the first dump
  // The game's normal priority (0x3B) on any core: it only works once every 3 minutes.
  if (R_SUCCEEDED(threadCreate(&g_hilo_pgo, HiloPgo, nullptr, nullptr, 64 * 1024, 0x3B, -2))) {
    threadStart(&g_hilo_pgo);
  }
}
}  // namespace

#endif
