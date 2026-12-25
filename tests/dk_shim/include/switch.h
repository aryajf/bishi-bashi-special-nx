/* Test only: the few libnx names gpu_dk_renderer.c uses, for a PC build. */
#pragma once
#include <stdint.h>
#include <time.h>
typedef uint64_t u64;
typedef struct NWindow { int unused; } NWindow;
static inline u64 armGetSystemTick(void)
{ struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (u64)t.tv_sec * 1000000000u + (u64)t.tv_nsec; }
static inline u64 armTicksToNs(u64 t) { return t; }
static inline NWindow *nwindowGetDefault(void) { static NWindow w; return &w; }
static inline int nwindowSetDimensions(NWindow *w, int x, int y) { (void)w; (void)x; (void)y; return 0; }
