/* Main menu, in-game menu, settings and FPS text (bbs_menu.c), and the
 * updater (bbs_update.c). */
#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* Main menu before the game: one frame. 0 = still open, 1 = start, 2 = exit. */
int  bbs_menu_boot_frame(void);
/* In-game menu: open it (the caller pauses the game), then one frame while the
 * game is held; returns 0 once it has closed. */
void bbs_menu_open_ingame(void);
int  bbs_menu_ingame_open(void);
int  bbs_menu_ingame_frame(void);
/* Menu music in place of the game's audio. 0 = not playing, buffer untouched. */
int  bbs_menu_music(int16_t *stereo, int frames, int rate);

/* For the renderer. */
int  bbs_ui_scale(int docked);                      /* wanted internal scale */
int  bbs_ui_dynamic(void);
int  bbs_ui_fps(double fps, int scale, const uint32_t **px, int *w, int *h);

/* From bbs_input.c: every controller together. */
uint16_t bbs_input_ui(void);                        /* PSX bits held */
int      bbs_input_combo(void);                     /* PLUS and MINUS */

/* The updater: the latest GitHub release of the repository in github.txt. */
typedef struct {
    char tag[64], url[512], name[128], sha256[65];
    long long size;
} BbsRelease;
typedef int (*BbsProgress)(long long done, long long total);   /* 1 = cancel */
/* 1 = a newer version is there, 0 = up to date, -1 = failed (err says why). */
int bbs_update_check(const char *current, BbsRelease *out, char *err, size_t n);
int bbs_update_install(const BbsRelease *r, BbsProgress progress, char *err, size_t n);  /* 0 = done */

#ifdef __cplusplus
}
#endif
