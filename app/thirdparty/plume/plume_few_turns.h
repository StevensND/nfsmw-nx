#pragma once
// Port 1454 (host code round, 2026-12-27): PLUME_FEW_TURNS stands before a loop that turns once or twice (a pass's targets, a barrier's
// textures, a clear's rectangles). GCC's -O3 knows only the array's length: it writes out all eight turns, or makes vectors of four with
// a second loop for the rest, 200 to 800 bytes that never run. What the loop does stays as it is.
#if defined(__GNUC__) && !defined(__clang__)
#define PLUME_FEW_TURNS _Pragma("GCC unroll 1") _Pragma("GCC novector")
#define PLUME_NO_VECTORS _Pragma("GCC novector")
#else
#define PLUME_FEW_TURNS
#define PLUME_NO_VECTORS
#endif
