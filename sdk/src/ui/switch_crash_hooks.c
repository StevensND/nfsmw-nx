/*
 * Silent deaths on Switch: abort, exit and whatever goes to stderr.
 *
 * newlib's abort returns to the HOME menu without a word (measured on the first
 * boot of the SDK, see switch_libc_supplement.c). rex::FatalError ends there, as do
 * std::terminate (an uncaught exception, a std::thread destroyed without join) and
 * Mesa's aborts. And they all warn on stderr first, which goes nowhere in an NRO.
 *
 * It has to be in the executable, in rexglue_switch_startup, and not in a library:
 * the definition of abort has to reach the link before the one in libc.a to
 * replace it.
 *
 *   stderr  -> <NRO folder>/logs/rex/rex_stderr.log, unbuffered, rewritten on every boot; blur-nx (2026-11-18):
 *              only while logging is on (RexSwitchStderrToFile, from logging.cpp), opened at its first write; with
 *              every log off the last 8 KB stay in memory and go into rex_crash.log if the game crashes
 *   abort -> <NRO folder>/logs/rex/rex_crash.log with the stack, and error 2345-0101
 *   exit  -> the same, error 2345-0103. The orderly shutdown does not go through exit
 *              (see windowed_app_main_switch.cpp), so getting here means some library
 *              decided to end the process on its own.
 *
 * The rexglue logs go to <NRO folder>/logs/rex/ and not to sdmc:/switch/, so they do not mix with
 * those of other programs or with the game's, which go to <NRO folder>/logs/. The folder comes from
 * argv[0], which libnx fills in before the constructors. Without argv[0], sdmc:/switch/ is used.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <sys/iosupport.h>
#include <sys/stat.h>
#include <unistd.h>

#include <switch.h>

/* Filled in by libnx (argv.c), which does not declare them in its headers. */
extern int __system_argc;
extern char** __system_argv;

/* Ends in '/'. Computed once at startup and never changes: the fault handler reads it without allocating memory. */
static char g_rex_log_dir[FS_MAX_PATH] = "sdmc:/switch/";

const char* RexSwitchLogDir(void) {
    return g_rex_log_dir;
}

static void RexSwitchInitLogDir(void) {
    if (__system_argc < 1 || !__system_argv || !__system_argv[0]) {
        return;
    }
    const char* nro = __system_argv[0];
    const char* bar = strrchr(nro, '/');
    if (!bar) {
        return;
    }
    /* without a device ("/switch/..."), the SD one: the path must also work for fsdevTranslatePath */
    const char* vulkan_device = strchr(nro, ':') ? "" : "sdmc:";
    char dir[FS_MAX_PATH];
    int n = snprintf(dir, sizeof(dir), "%s%.*slogs", vulkan_device, (int)(bar - nro + 1), nro);
    if (n <= 0 || (size_t)n + sizeof("/rex/") > sizeof(dir)) {
        return;
    }
    mkdir(dir, 0777);
    strcat(dir, "/rex");
    mkdir(dir, 0777);
    struct stat st;
    if (stat(dir, &st) == 0 && S_ISDIR(st.st_mode)) {
        strcat(dir, "/");
        strcpy(g_rex_log_dir, dir);
    }
}

void RexSwitchCrashLog(const char* reason, const ThreadExceptionDump* ctx, u64 stack, u64 pc);

/* nfsmw-nx (its SDK of 03/11, build 250; rebase 2026-12-02): START-UP MILESTONES. The console sometimes hangs whole at
 * the game's start, with no log: a forced restart loses whatever was not flushed. Each milestone opens, writes, closes
 * and commits to the SD, with the system tick, to know how far it got. Start-up only; they add up in
 * rex_arranque.log. */
void RexSwitchHito(const char* what) {
    if (!g_rex_log_dir[0]) {
        return;
    }
    char path[FS_MAX_PATH];
    snprintf(path, sizeof(path), "%srex_arranque.log", g_rex_log_dir);
    FILE* f = fopen(path, "a");
    if (f) {
        fprintf(f, "%llu %s\n", (unsigned long long)armTicksToNs(armGetSystemTick()) / 1000000ull, what);
        // fclose does not flush the file in libnx: fsync before closing.
        fflush(f);
        fsync(fileno(f));
        fclose(f);
    }
    fsdevCommitDevice("sdmc");
}

/* renut-ultimate (2026-11-20, port 193): TFU-nx's of 2026-11-12, as S4ep1-nx carries it (github.com/FurryLilManChild/
 * S4ep1-nx, GPL-3.0): the build's stamp (the app's commit), the first line of rex_stderr.log, of rex_profile.log and of
 * every crash report, so each log is tied to its NRO and ELF. The app defines
 * it (app/src/build_stamp.cpp); this is the fallback. */
__attribute__((weak)) const char* RexAppBuildStamp(void) {
    return "unknown build";
}

/* Port 193 (TFU-nx's): the last launch's log kept as <name>.prev.log before the new one is made (a test often takes
 * two launches, and the second erased the first's). A file that cannot be renamed is deleted. */
static void RexKeepPreviousLog(const char* name) {
    char path[FS_MAX_PATH], prev[FS_MAX_PATH];
    snprintf(path, sizeof(path), "%s%s.log", g_rex_log_dir, name);
    snprintf(prev, sizeof(prev), "%s%s.prev.log", g_rex_log_dir, name);
    remove(prev);
    if (rename(path, prev) != 0) {
        remove(path);
    }
}

void abort(void) {
    RexSwitchCrashLog("abort()", NULL, (u64)__builtin_frame_address(0),
                      (u64)__builtin_return_address(0));
    diagAbortWithResult(MAKERESULT(Module_Libnx, 101));
}

static void RexSwitchExitHook(void) {
    RexSwitchCrashLog("exit() outside an orderly shutdown", NULL, (u64)__builtin_frame_address(0),
                      (u64)__builtin_return_address(0));
    diagAbortWithResult(MAKERESULT(Module_Libnx, 103));
}

/*
 * blur-nx (2026-11-18; crash reports only): stderr goes to a
 * device of its own ("rexstderr:"). Before, rex_stderr.log was made at every boot and the SDK's modules (SaltyNX,
 * APM) wrote their status lines to it in every run, so a release with every log off still wrote a log each start.
 * Now, until the logger says logging is on (RexSwitchStderrToFile(1), from sdk/src/core/logging.cpp), what reaches
 * stderr is kept in memory, the last REX_STDERR_KEEP bytes, and a crash report carries it (RexSwitchStderrRecent, read
 * by RexSwitchCrashLog into rex_crash.log): nothing is written in normal play, and a crash still says what stderr saw
 * before it (Mesa's, libnx's, an uncaught exception's message). With logging on, the kept bytes and everything after
 * go to rex_stderr.log, opened at the first write. A failed open drops what is written, as stderr did with no file.
 */
#define REX_STDERR_KEEP 8192
static char g_rex_stderr_keep[REX_STDERR_KEEP];
static size_t g_rex_stderr_kept;
static volatile int g_rex_stderr_to_file;
static int g_rex_stderr_fd = -1;
static int g_rex_stderr_failed;

/*
 * Port 527 (mw3-nx v1.0.1, its switch_crash_hooks.c; hardened): the keep buffer and the file under a lock of their own.
 * The comment on RexStderrKeep said every write comes under stderr's lock: fprintf's do (newlib locks the FILE), but a
 * write to stderr's descriptor reaches RexStderrWrite with no lock, so two threads could move the kept bytes at once
 * and the count could pass REX_STDERR_KEEP (a memcpy past the buffer). RexSwitchStderrToFile took stderr's FILE lock;
 * now it and every write take this recursive one (recursive: a write made while one is in progress, from the same
 * thread, cannot deadlock). REX_STDERR_OWN_LOCK=0 at build time: stderr's FILE lock as before.
 */
#ifndef REX_STDERR_OWN_LOCK
#define REX_STDERR_OWN_LOCK 1
#endif
#if REX_STDERR_OWN_LOCK
static RMutex g_rex_stderr_lock;  /* zero is unlocked (libnx's rmutexInit) */
#define REX_STDERR_LOCK() rmutexLock(&g_rex_stderr_lock)
#define REX_STDERR_UNLOCK() rmutexUnlock(&g_rex_stderr_lock)
#else
#define REX_STDERR_LOCK() ((void)0)
#define REX_STDERR_UNLOCK() ((void)0)
#endif

static int RexStderrFile(void) {
    if (g_rex_stderr_fd < 0 && !g_rex_stderr_failed) {
        char path[FS_MAX_PATH];
        snprintf(path, sizeof(path), "%srex_stderr.log", g_rex_log_dir);
        RexKeepPreviousLog("rex_stderr");  /* port 193 */
        g_rex_stderr_fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
        if (g_rex_stderr_fd < 0) {
            g_rex_stderr_failed = 1;
        } else {
            /* port 193: the build stamp first */
            const char* stamp = RexAppBuildStamp();
            write(g_rex_stderr_fd, stamp, strlen(stamp));
            write(g_rex_stderr_fd, "\n", 1);
        }
    }
    return g_rex_stderr_fd;
}

/* The bytes kept: the last REX_STDERR_KEEP written (called under g_rex_stderr_lock, port 527). */
static void RexStderrKeep(const char* ptr, size_t len) {
    if (g_rex_stderr_kept > REX_STDERR_KEEP) g_rex_stderr_kept = REX_STDERR_KEEP;  /* port 527: never past the end */
    if (len >= REX_STDERR_KEEP) {
        memcpy(g_rex_stderr_keep, ptr + len - REX_STDERR_KEEP, REX_STDERR_KEEP);
        g_rex_stderr_kept = REX_STDERR_KEEP;
        return;
    }
    if (g_rex_stderr_kept + len > REX_STDERR_KEEP) {
        const size_t drop = g_rex_stderr_kept + len - REX_STDERR_KEEP;
        memmove(g_rex_stderr_keep, g_rex_stderr_keep + drop, g_rex_stderr_kept - drop);
        g_rex_stderr_kept -= drop;
    }
    memcpy(g_rex_stderr_keep + g_rex_stderr_kept, ptr, len);
    g_rex_stderr_kept += len;
}

static ssize_t RexStderrWrite(struct _reent* r, void* fd, const char* ptr, size_t len) {
    (void)r;
    (void)fd;
    REX_STDERR_LOCK();
    if (!g_rex_stderr_to_file) {
        RexStderrKeep(ptr, len);
        REX_STDERR_UNLOCK();
        return (ssize_t)len;
    }
    const int file = RexStderrFile();
    const ssize_t written = file < 0 ? (ssize_t)len : write(file, ptr, len);
    REX_STDERR_UNLOCK();
    return written;
}

/* sdk/src/core/logging.cpp, once the log levels are known: on (1) when anything is logged. */
void RexSwitchStderrToFile(int on) {
    if (!on || g_rex_stderr_to_file) return;
#if REX_STDERR_OWN_LOCK
    REX_STDERR_LOCK();
    if (g_rex_stderr_to_file) {  /* another thread turned it on meanwhile */
        REX_STDERR_UNLOCK();
        return;
    }
#else
    flockfile(stderr);
#endif
    g_rex_stderr_to_file = 1;
    const int file = RexStderrFile();
    if (file >= 0 && g_rex_stderr_kept) write(file, g_rex_stderr_keep, g_rex_stderr_kept);
    g_rex_stderr_kept = 0;
#if REX_STDERR_OWN_LOCK
    REX_STDERR_UNLOCK();
#else
    funlockfile(stderr);
#endif
}

/* For the crash report: what stderr saw while it was kept in memory (NULL when it goes to rex_stderr.log). Read
 * without the lock: a crash may come from inside a write. */
const char* RexSwitchStderrRecent(size_t* len) {
    *len = g_rex_stderr_to_file ? 0 : g_rex_stderr_kept;
    return *len ? g_rex_stderr_keep : NULL;
}

static int RexStderrOpen(struct _reent* r, void* file, const char* path, int flags, int mode) {
    (void)r;
    (void)file;
    (void)path;
    (void)flags;
    (void)mode;
    return 0;
}

static int RexStderrClose(struct _reent* r, void* fd) {
    (void)r;
    (void)fd;
    return 0;
}

static const devoptab_t g_rex_stderr_device = {
    .name = "rexstderr",
    .structSize = sizeof(int),
    .open_r = RexStderrOpen,
    .close_r = RexStderrClose,
    .write_r = RexStderrWrite,
};

/*
 * Priority 101, the first one allowed: before any static constructor of the
 * SDK, which can also die. The SD is already mounted: __appInit runs before the
 * constructors.
 */
__attribute__((constructor(101)))
static void RexSwitchCrashHooksInit(void) {
    RexSwitchInitLogDir();
    if (AddDevice(&g_rex_stderr_device) >= 0 && freopen("rexstderr:/", "w", stderr)) {
        setvbuf(stderr, NULL, _IONBF, 0);
    } else {
        char path[FS_MAX_PATH];  /* the device refused: the file at once, as before */
        snprintf(path, sizeof(path), "%srex_stderr.log", g_rex_log_dir);
        RexKeepPreviousLog("rex_stderr");  /* port 193 */
        if (freopen(path, "w", stderr)) {
            setvbuf(stderr, NULL, _IONBF, 0);
            fprintf(stderr, "%s\n", RexAppBuildStamp());
        }
    }
    atexit(RexSwitchExitHook);
}
