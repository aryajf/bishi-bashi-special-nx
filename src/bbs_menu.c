/* The port's own screens, drawn on the CPU into an ARGB canvas and shown by
 * the deko3d renderer (bbs_dk_show): the main menu over the title picture,
 * the settings list, the menu over a paused game (PLUS + MINUS), the updater
 * and the FPS text. */
#include <mpg123.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <time.h>
#ifdef __SWITCH__
#include <switch.h>
#endif

#include "bbs_dk.h"
#include "bbs_menu.h"
#include "stb_image.h"

#ifndef BBS_VERSION
#define BBS_VERSION "0.0.0"
#endif
#define SCREEN_W 1920
#define SCREEN_H 1080
#define PANEL_W 1180
#define PANEL_H 800

enum { K_SELECT = 1 << 0, K_START = 1 << 3, K_UP = 1 << 4, K_RIGHT = 1 << 5,
       K_DOWN = 1 << 6, K_LEFT = 1 << 7, K_BACK = 1 << 14, K_OK = 1 << 13 };

/* ---- the picture and the music, linked in ---------------------------------- */
#define BLOB(sym, file) \
    __asm__(".pushsection .rodata." #sym ",\"a\",%progbits\n.balign 16\n" \
            ".global bbs_" #sym "\n.global bbs_" #sym "_end\n" \
            "bbs_" #sym ":\n.incbin \"" file "\"\nbbs_" #sym "_end:\n.popsection\n"); \
    extern const uint8_t bbs_##sym[], bbs_##sym##_end[];
BLOB(bg_jpg, "background.jpg")
BLOB(music_mp3, "music.mp3")

/* ---- settings --------------------------------------------------------------- */
#define SETTINGS_FILE "bbs-settings.txt"
static const int k_res_lines[] = { 240, 480, 720, 960, 1080 };   /* scale 1..5 */
static struct { int fps, dyn, handheld, docked, music; } s_set = { 0, 0, 5, 5, 1 };
static int s_set_loaded;

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static void settings_load(void)
{
    if (s_set_loaded) return;
    s_set_loaded = 1;
    FILE *f = fopen(SETTINGS_FILE, "r");
    if (!f) return;
    char line[96];
    while (fgets(line, sizeof line, f)) {
        int v;
        if (sscanf(line, "show_fps=%d", &v) == 1) s_set.fps = !!v;
        else if (sscanf(line, "dynamic_resolution=%d", &v) == 1) s_set.dyn = !!v;
        else if (sscanf(line, "handheld_scale=%d", &v) == 1) s_set.handheld = clampi(v, 1, 5);
        else if (sscanf(line, "docked_scale=%d", &v) == 1) s_set.docked = clampi(v, 1, 5);
        else if (sscanf(line, "menu_music=%d", &v) == 1) s_set.music = !!v;
    }
    fclose(f);
}

static void settings_save(void)
{
    FILE *f = fopen(SETTINGS_FILE, "w");
    if (!f) return;
    fprintf(f, "show_fps=%d\ndynamic_resolution=%d\nhandheld_scale=%d\ndocked_scale=%d\nmenu_music=%d\n",
            s_set.fps, s_set.dyn, s_set.handheld, s_set.docked, s_set.music);
    fclose(f);
}

int bbs_ui_scale(int docked) { settings_load(); return docked ? s_set.docked : s_set.handheld; }
int bbs_ui_dynamic(void) { settings_load(); return s_set.dyn; }

/* ---- drawing ---------------------------------------------------------------- */
typedef struct { uint32_t *px; int w, h; } Canvas;

/* 5x7, one byte a column, bit 0 on top: ASCII 32..90. */
static const uint8_t k_font[59][5] = {
    {0,0,0,0,0},{0,0,0x5F,0,0},{0,7,0,7,0},{0x14,0x7F,0x14,0x7F,0x14},{0x24,0x2A,0x7F,0x2A,0x12},
    {0x23,0x13,8,0x64,0x62},{0x36,0x49,0x55,0x22,0x50},{0,5,3,0,0},{0,0x1C,0x22,0x41,0},{0,0x41,0x22,0x1C,0},
    {0x14,8,0x3E,8,0x14},{8,8,0x3E,8,8},{0,0x50,0x30,0,0},{8,8,8,8,8},{0,0x60,0x60,0,0},{0x20,0x10,8,4,2},
    {0x3E,0x51,0x49,0x45,0x3E},{0,0x42,0x7F,0x40,0},{0x42,0x61,0x51,0x49,0x46},{0x21,0x41,0x45,0x4B,0x31},
    {0x18,0x14,0x12,0x7F,0x10},{0x27,0x45,0x45,0x45,0x39},{0x3C,0x4A,0x49,0x49,0x30},{1,0x71,9,5,3},
    {0x36,0x49,0x49,0x49,0x36},{6,0x49,0x49,0x29,0x1E},{0,0x36,0x36,0,0},{0,0x56,0x36,0,0},{8,0x14,0x22,0x41,0},
    {0x14,0x14,0x14,0x14,0x14},{0,0x41,0x22,0x14,8},{2,1,0x51,9,6},{0x32,0x49,0x79,0x41,0x3E},
    {0x7E,0x11,0x11,0x11,0x7E},{0x7F,0x49,0x49,0x49,0x36},{0x3E,0x41,0x41,0x41,0x22},{0x7F,0x41,0x41,0x22,0x1C},
    {0x7F,0x49,0x49,0x49,0x41},{0x7F,9,9,9,1},{0x3E,0x41,0x49,0x49,0x7A},{0x7F,8,8,8,0x7F},{0,0x41,0x7F,0x41,0},
    {0x20,0x40,0x41,0x3F,1},{0x7F,8,0x14,0x22,0x41},{0x7F,0x40,0x40,0x40,0x40},{0x7F,2,0x0C,2,0x7F},
    {0x7F,4,8,0x10,0x7F},{0x3E,0x41,0x41,0x41,0x3E},{0x7F,9,9,9,6},{0x3E,0x41,0x51,0x21,0x5E},
    {0x7F,9,0x19,0x29,0x46},{0x46,0x49,0x49,0x49,0x31},{1,1,0x7F,1,1},{0x3F,0x40,0x40,0x40,0x3F},
    {0x1F,0x20,0x40,0x20,0x1F},{0x3F,0x40,0x38,0x40,0x3F},{0x63,0x14,8,0x14,0x63},{7,8,0x70,8,7},
    {0x61,0x51,0x49,0x45,0x43}
};

static void fill(Canvas *c, int x, int y, int w, int h, uint32_t col)
{
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > c->w) w = c->w - x;
    if (y + h > c->h) h = c->h - y;
    for (int j = 0; j < h; ++j) {
        uint32_t *p = c->px + (size_t)(y + j) * c->w + x;
        for (int i = 0; i < w; ++i) p[i] = col;
    }
}

static int inside_round(int i, int j, int w, int h, int r)
{
    int dx = i < r ? r - i : i >= w - r ? i - (w - r - 1) : 0;
    int dy = j < r ? r - j : j >= h - r ? j - (h - r - 1) : 0;
    return dx * dx + dy * dy <= r * r;
}

static void round_box(Canvas *c, int x, int y, int w, int h, int r, uint32_t col)
{
    for (int j = 0; j < h; ++j)
        for (int i = 0; i < w; ++i)
            if (inside_round(i, j, w, h, r) && x + i >= 0 && y + j >= 0 && x + i < c->w && y + j < c->h)
                c->px[(size_t)(y + j) * c->w + x + i] = col;
}

static int text_width(const char *s, int k) { int n = (int)strlen(s); return n ? (n * 6 - 1) * k : 0; }

static void text_raw(Canvas *c, int x, int y, const char *s, int k, uint32_t col)
{
    for (; *s; ++s, x += 6 * k) {
        int ch = (unsigned char)*s;
        if (ch >= 'a' && ch <= 'z') ch -= 32;
        if (ch == '_') { fill(c, x, y + 6 * k, 5 * k, k, col); continue; }
        if (ch < 32 || ch > 90) ch = '?';
        for (int cx = 0; cx < 5; ++cx)
            for (int cy = 0; cy < 7; ++cy)
                if (k_font[ch - 32][cx] >> cy & 1) fill(c, x + cx * k, y + cy * k, k, k, col);
    }
}

/* White with a dark outline, the look of the title picture's lettering. */
static void text(Canvas *c, int x, int y, const char *s, int k, uint32_t col)
{
    int o = k > 2 ? k * 2 / 3 : 1;
    for (int dx = -1; dx <= 1; ++dx)
        for (int dy = -1; dy <= 1; ++dy)
            if (dx || dy) text_raw(c, x + dx * o, y + dy * o, s, k, 0xFF3A0A32);
    text_raw(c, x, y, s, k, col);
}

static void text_mid(Canvas *c, int cx, int y, const char *s, int k, uint32_t col)
{
    text(c, cx - text_width(s, k) / 2, y, s, k, col);
}

/* ---- the title picture and its four buttons --------------------------------- */
typedef struct { int x, y, w, h; } Box;
static const Box k_btn[4] = { { 76, 323, 622, 125 }, { 101, 483, 537, 105 },
                              { 101, 627, 537, 106 }, { 101, 767, 537, 119 } };
static uint32_t *s_bg;                 /* every button unselected */
static uint32_t *s_sel[4];             /* each button's rectangle, selected */
static Canvas s_screen;

/* Swaps the buttons' fill between pink and yellow; lettering and rims stay. */
static uint32_t recolour(uint32_t p, int to_yellow)
{
    int r = p >> 16 & 255, g = p >> 8 & 255, b = p & 255;
    if (to_yellow) {
        if (r > 170 && g < 110 && b > 70 && b < 215)
            return 0xFF000000u | 255u << 16 | (uint32_t)clampi(196 + g / 4, 0, 255) << 8 | 24;
    } else if (r > 200 && g > 130 && b < 130) {
        return 0xFF000000u | 232u << 16 | (uint32_t)(g > 225 ? 40 : 14) << 8 | 126;
    }
    return p;
}

static int art_load(void)
{
    static int state;
    if (state) return state > 0;
    state = -1;
    int w = 0, h = 0, n = 0;
    uint8_t *rgba = stbi_load_from_memory(bbs_bg_jpg, (int)(bbs_bg_jpg_end - bbs_bg_jpg), &w, &h, &n, 4);
    s_bg = malloc(SCREEN_W * SCREEN_H * 4);
    s_screen.px = malloc(SCREEN_W * SCREEN_H * 4);
    s_screen.w = SCREEN_W;
    s_screen.h = SCREEN_H;
    if (!rgba || w != SCREEN_W || h != SCREEN_H || !s_bg || !s_screen.px) {
        fprintf(stderr, "[menu] the title picture did not load\n");
        stbi_image_free(rgba);
        return 0;
    }
    for (int i = 0; i < SCREEN_W * SCREEN_H; ++i)
        s_bg[i] = 0xFF000000u | (uint32_t)rgba[i * 4] << 16 | (uint32_t)rgba[i * 4 + 1] << 8 | rgba[i * 4 + 2];
    stbi_image_free(rgba);
    for (int b = 0; b < 4; ++b) {
        Box q = k_btn[b];
        s_sel[b] = malloc((size_t)q.w * q.h * 4);
        if (!s_sel[b]) return 0;
        for (int j = 0; j < q.h; ++j)
            for (int i = 0; i < q.w; ++i) {
                uint32_t *p = s_bg + (size_t)(q.y + j) * SCREEN_W + q.x + i;
                int in = i >= 9 && j >= 9 && i < q.w - 9 && j < q.h - 9 &&
                         inside_round(i - 9, j - 9, q.w - 18, q.h - 18, 34);
                /* START GAME is drawn selected in the picture. */
                s_sel[b][j * q.w + i] = in && b ? recolour(*p, 1) : *p;
                if (in && !b) *p = recolour(*p, 0);
            }
    }
    state = 1;
    return 1;
}

/* ---- music ------------------------------------------------------------------ */
static mpg123_handle *s_mp3;
static size_t s_mp3_at;
static volatile int s_music_on;
static int16_t s_pcm[4096];
static int s_pcm_n, s_pcm_i, s_mp3_rate = 44100;
static uint32_t s_frac;

static ssize_t mem_read(void *h, void *buf, size_t n)
{
    (void)h;
    size_t size = (size_t)(bbs_music_mp3_end - bbs_music_mp3);
    if (s_mp3_at >= size) return 0;
    if (n > size - s_mp3_at) n = size - s_mp3_at;
    memcpy(buf, bbs_music_mp3 + s_mp3_at, n);
    s_mp3_at += n;
    return (ssize_t)n;
}

static off_t mem_seek(void *h, off_t off, int whence)
{
    (void)h;
    off_t size = (off_t)(bbs_music_mp3_end - bbs_music_mp3);
    off_t to = whence == SEEK_SET ? off : whence == SEEK_CUR ? (off_t)s_mp3_at + off : size + off;
    if (to < 0 || to > size) return -1;
    s_mp3_at = (size_t)to;
    return to;
}

static int music_open(void)
{
    if (s_mp3) return 1;
    mpg123_init();
    mpg123_handle *h = mpg123_new(NULL, NULL);
    if (!h) return 0;
    s_mp3_at = 0;
    long rate = 0;
    int ch = 0, enc = 0;
    mpg123_param(h, MPG123_ADD_FLAGS, MPG123_FORCE_STEREO | MPG123_QUIET, 0);
    mpg123_replace_reader_handle(h, mem_read, mem_seek, NULL);
    if (mpg123_open_handle(h, &s_mp3_at) != MPG123_OK || mpg123_getformat(h, &rate, &ch, &enc) != MPG123_OK) {
        mpg123_delete(h);
        return 0;
    }
    mpg123_format_none(h);
    mpg123_format(h, rate, MPG123_STEREO, MPG123_ENC_SIGNED_16);
    s_mp3_rate = (int)rate;
    s_pcm_n = s_pcm_i = 0;
    s_mp3 = h;
    return 1;
}

int bbs_menu_music(int16_t *out, int frames, int rate)
{
    if (!s_music_on || !s_mp3 || rate <= 0) return 0;
    uint32_t step = (uint32_t)(((uint64_t)s_mp3_rate << 16) / (uint32_t)rate);
    for (int i = 0; i < frames; ++i) {
        while (s_pcm_i >= s_pcm_n) {
            size_t got = 0;
            int rc = mpg123_read(s_mp3, (void *)s_pcm, sizeof s_pcm, &got);
            s_pcm_i -= s_pcm_n;
            s_pcm_n = (int)(got / 4);
            if (rc == MPG123_DONE || (!got && rc != MPG123_OK && rc != MPG123_NEW_FORMAT)) {
                mpg123_seek(s_mp3, 0, SEEK_SET);                 /* loop */
                if (!got) { memset(out + i * 2, 0, (size_t)(frames - i) * 4); return 1; }
            }
        }
        out[i * 2] = s_pcm[s_pcm_i * 2];
        out[i * 2 + 1] = s_pcm[s_pcm_i * 2 + 1];
        s_frac += step;
        s_pcm_i += (int)(s_frac >> 16);
        s_frac &= 0xFFFF;
    }
    return 1;
}

static void music_update(void) { s_music_on = s_set.music && music_open(); }

/* ---- input ------------------------------------------------------------------ */
static double now_s(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}

static uint16_t s_held = 0xFFFF;       /* what was down last frame */
static double s_repeat;

/* Buttons newly pressed; directions repeat while held. */
static uint16_t pressed(void)
{
    uint16_t h = bbs_input_ui(), p = h & (uint16_t)~s_held;
    double t = now_s();
    if (p) s_repeat = t + 0.4;
    else if ((h & (K_UP | K_DOWN | K_LEFT | K_RIGHT)) && t > s_repeat) {
        p = h & (K_UP | K_DOWN | K_LEFT | K_RIGHT);
        s_repeat = t + 0.12;
    }
    s_held = h;
    return p;
}

/* A new tap, in screen pixels. */
static int tapped(int *x, int *y)
{
#ifdef __SWITCH__
    static int down;
    HidTouchScreenState t = { 0 };
    int now = hidGetTouchScreenStates(&t, 1) && t.count > 0;
    int fresh = now && !down;
    down = now;
    if (!fresh) return 0;
    *x = (int)t.touches[0].x * 3 / 2;              /* the panel is 1280x720 */
    *y = (int)t.touches[0].y * 3 / 2;
    return 1;
#else
    (void)x; (void)y;
    return 0;
#endif
}

/* ---- the settings list (main menu and in game) ------------------------------ */
enum { ROW_FPS, ROW_DYN, ROW_HANDHELD, ROW_DOCKED, ROW_MUSIC, ROW_BACK, ROWS };
#define ROW_Y(i) (150 + (i) * 92)

static void settings_draw(Canvas *c, int row, const char *title, const char *back)
{
    static const char *const name[ROWS] = { "SHOW FPS", "DYNAMIC RESOLUTION", "HANDHELD RESOLUTION",
                                            "DOCKED RESOLUTION", "MENU MUSIC", "" };
    fill(c, 0, 0, c->w, c->h, 0xFF3A0A32);
    fill(c, 10, 10, c->w - 20, c->h - 20, 0xFFFFC414);
    fill(c, 22, 22, c->w - 44, c->h - 44, 0xFFC80E70);
    text_mid(c, c->w / 2, 52, title, 8, 0xFFFFFFFF);
    for (int i = 0; i < ROWS; ++i) {
        int y = ROW_Y(i), on = i == row;
        round_box(c, 50, y, c->w - 100, 80, 26, 0xFF3A0A32);
        round_box(c, 56, y + 6, c->w - 112, 68, 22, on ? 0xFFFFC414 : 0xFFE81080);
        if (i == ROW_BACK) { text_mid(c, c->w / 2, y + 23, back, 5, 0xFFFFFFFF); continue; }
        text(c, 90, y + 23, name[i], 5, 0xFFFFFFFF);
        char v[32];
        if (i == ROW_FPS) snprintf(v, sizeof v, "%s", s_set.fps ? "SHOW" : "HIDE");
        else if (i == ROW_DYN) snprintf(v, sizeof v, "%s", s_set.dyn ? "ON" : "OFF");
        else if (i == ROW_MUSIC) snprintf(v, sizeof v, "%s", s_set.music ? "ON" : "OFF");
        else snprintf(v, sizeof v, "%dP", k_res_lines[(i == ROW_HANDHELD ? s_set.handheld : s_set.docked) - 1]);
        char shown[48];
        snprintf(shown, sizeof shown, on ? "< %s >" : "%s", v);
        text(c, c->w - 90 - text_width(shown, 5), y + 23, shown, 5, 0xFFFFFFFF);
    }
    text_mid(c, c->w / 2, c->h - 70, "UP/DOWN: PILIH   LEFT/RIGHT: UBAH   B: KEMBALI", 3, 0xFFFFFFFF);
}

static void setting_change(int row, int dir)
{
    if (row == ROW_FPS) s_set.fps ^= 1;
    else if (row == ROW_DYN) s_set.dyn ^= 1;
    else if (row == ROW_MUSIC) s_set.music ^= 1;
    else if (row == ROW_HANDHELD) s_set.handheld = (s_set.handheld - 1 + dir + 5) % 5 + 1;
    else if (row == ROW_DOCKED) s_set.docked = (s_set.docked - 1 + dir + 5) % 5 + 1;
    else return;
    settings_save();
}

/* 0 = stay, 1 = leave the list. x0/y0: where the list is on the screen. */
static int settings_input(int *row, uint16_t p, int x0, int y0)
{
    int tx, ty, tap = 0;
    if (tapped(&tx, &ty)) {
        tx -= x0; ty -= y0;
        for (int i = 0; i < ROWS; ++i)
            if (tx >= 50 && tx < PANEL_W - 50 && ty >= ROW_Y(i) && ty < ROW_Y(i) + 80) {
                *row = i;
                tap = tx < PANEL_W * 2 / 3 && i != ROW_BACK ? 1 : 2;
                if (i == ROW_BACK) return 1;
            }
    }
    if (p & K_UP) *row = (*row + ROWS - 1) % ROWS;
    if (p & K_DOWN) *row = (*row + 1) % ROWS;
    if (p & K_LEFT) setting_change(*row, -1);
    if ((p & K_RIGHT) || tap == 2) setting_change(*row, 1);
    if (p & K_OK) { if (*row == ROW_BACK) return 1; setting_change(*row, 1); }
    return (p & (K_BACK | K_START)) != 0;
}

/* ---- the updater's screen --------------------------------------------------- */
static BbsRelease s_rel;
static char s_line1[96], s_line2[96];
static double s_bar = -1;
static int s_update;            /* 0 = closed, 1 = message, 2 = offer, 3 = done */

static void update_draw(void)
{
    static uint32_t px[PANEL_W * 520];
    Canvas c = { px, PANEL_W, 520 };
    fill(&c, 0, 0, c.w, c.h, 0xFF3A0A32);
    fill(&c, 10, 10, c.w - 20, c.h - 20, 0xFFFFC414);
    fill(&c, 22, 22, c.w - 44, c.h - 44, 0xFFC80E70);
    text_mid(&c, c.w / 2, 56, "UPDATE GAME", 8, 0xFFFFFFFF);
    text_mid(&c, c.w / 2, 190, s_line1, 4, 0xFFFFFFFF);
    text_mid(&c, c.w / 2, 260, s_line2, 4, 0xFFFFC414);
    if (s_bar >= 0) {
        fill(&c, 140, 330, c.w - 280, 40, 0xFF3A0A32);
        fill(&c, 146, 336, (int)((c.w - 292) * s_bar), 28, 0xFFFFC414);
    }
    text_mid(&c, c.w / 2, 440, s_update == 2 ? "A: UNDUH DAN PASANG   B: BATAL" :
             s_update == 3 ? "A: TUTUP GAME" : "B: KEMBALI", 3, 0xFFFFFFFF);
    for (int y = 0; y < c.h; ++y)
        memcpy(s_screen.px + (size_t)(y + 280) * SCREEN_W + (SCREEN_W - PANEL_W) / 2, px + (size_t)y * c.w, c.w * 4);
}

static void show_screen(void) { bbs_dk_show(s_screen.px, SCREEN_W, SCREEN_H, 0, 0, 0); }

static void update_show(const char *a, const char *b)
{
    snprintf(s_line1, sizeof s_line1, "%s", a);
    snprintf(s_line2, sizeof s_line2, "%s", b);
    update_draw();
    show_screen();
}

static int update_progress(long long done, long long total)
{
    static double last;
    if (now_s() - last < 0.1) return 0;
    last = now_s();
    char b[64];
    s_bar = total > 0 ? (double)done / (double)total : 0;
    if (s_bar > 1) s_bar = 1;
    snprintf(b, sizeof b, "%.1f / %.1f MB", done / 1048576.0, total / 1048576.0);
    update_show("MENGUNDUH...   B: BATAL", b);
    return (bbs_input_ui() & K_BACK) != 0;
}

static void update_start(void)
{
    char err[96] = "", a[96];
    s_update = 1;
    s_bar = -1;
    update_show("MENGECEK VERSI DI GITHUB...", "");
    int r = bbs_update_check(BBS_VERSION, &s_rel, err, sizeof err);
    if (r < 0) {
        update_show("GAGAL MENGECEK UPDATE", err);
    } else if (!r) {
        update_show("GAME SUDAH VERSI TERBARU", "VERSI " BBS_VERSION);
    } else {
        s_update = 2;
        snprintf(a, sizeof a, "VERSI BARU: %s   (SEKARANG: %s)", s_rel.tag, BBS_VERSION);
        update_show(a, s_rel.name);
    }
}

static void update_install(void)
{
    char err[96] = "";
    s_update = 1;
    s_bar = 0;
    update_show("MENGUNDUH...", "");
    if (bbs_update_install(&s_rel, update_progress, err, sizeof err) == 0) {
        s_update = 3;
        s_bar = 1;
        update_show("UPDATE TERPASANG", "BUKA LAGI GAME DARI HOMEBREW MENU");
    } else {
        s_bar = -1;
        update_show("UPDATE GAGAL, GAME TIDAK BERUBAH", err);
    }
    s_held = 0xFFFF;
}

/* ---- the main menu ---------------------------------------------------------- */
static int s_item, s_in_settings, s_row;

int bbs_menu_boot_frame(void)
{
    settings_load();
    if (!art_load()) return 1;
    music_update();
    uint16_t p = pressed();
    int tx, ty;

    memcpy(s_screen.px, s_bg, SCREEN_W * SCREEN_H * 4);
    Box q = k_btn[s_item];
    for (int j = 0; j < q.h; ++j)
        memcpy(s_screen.px + (size_t)(q.y + j) * SCREEN_W + q.x, s_sel[s_item] + (size_t)j * q.w, (size_t)q.w * 4);
    /* A bouncing arrow beside the selected button. */
    int ax = q.x + q.w + 14 + (int)(now_s() * 24) % 14, ay = q.y + q.h / 2;
    for (int i = 0; i < 34; ++i) fill(&s_screen, ax + i - 3, ay - 37 + i - 1, 1, 2 * (37 - i) + 1, 0xFF3A0A32);
    for (int i = 0; i < 28; ++i) fill(&s_screen, ax + i, ay - 30 + i, 1, 2 * (30 - i) + 1, 0xFFFFFFFF);

    if (s_update) {
        if (s_update == 2 && (p & K_OK)) { update_install(); return 0; }
        if (s_update == 3 && (p & (K_OK | K_START))) return 2;
        if (s_update != 3 && (p & (K_BACK | K_START))) s_update = 0;
        else { update_draw(); show_screen(); return 0; }
    } else if (s_in_settings) {
        int x0 = (SCREEN_W - PANEL_W) / 2, y0 = (SCREEN_H - PANEL_H) / 2;
        static uint32_t px[PANEL_W * PANEL_H];
        Canvas c = { px, PANEL_W, PANEL_H };
        if (settings_input(&s_row, p, x0, y0)) s_in_settings = 0;
        else {
            settings_draw(&c, s_row, "SETTING", "BACK");
            for (int y = 0; y < c.h; ++y)
                memcpy(s_screen.px + (size_t)(y + y0) * SCREEN_W + x0, px + (size_t)y * c.w, c.w * 4);
        }
    } else {
        int go = -1;
        if (tapped(&tx, &ty))
            for (int i = 0; i < 4; ++i)
                if (tx >= k_btn[i].x && tx < k_btn[i].x + k_btn[i].w && ty >= k_btn[i].y && ty < k_btn[i].y + k_btn[i].h)
                    go = s_item = i;
        if (p & K_UP) s_item = (s_item + 3) % 4;
        if (p & K_DOWN) s_item = (s_item + 1) % 4;
        if (p & (K_OK | K_START)) go = s_item;
        if (go == 0) { s_music_on = 0; show_screen(); return 1; }
        if (go == 1) { s_in_settings = 1; s_row = 0; }
        if (go == 2) { update_start(); return 0; }
        if (go == 3) { s_music_on = 0; return 2; }
    }
    show_screen();
    return 0;
}

/* ---- the menu over a paused game --------------------------------------------- */
static int s_ingame, s_ingame_row, s_release;

void bbs_menu_open_ingame(void)
{
    settings_load();
    s_ingame = 1;
    s_ingame_row = 0;
    s_held = 0xFFFF;
    s_release = 0;
}

int bbs_menu_ingame_open(void) { return s_ingame; }

int bbs_menu_ingame_frame(void)
{
    static uint32_t px[PANEL_W * PANEL_H];
    Canvas c = { px, PANEL_W, PANEL_H };
    int x0 = (SCREEN_W - PANEL_W) / 2, y0 = (SCREEN_H - PANEL_H) / 2;
    if (!s_ingame) return 0;
    uint16_t p = pressed();
    /* The combo that opened it has to be let go first. */
    if (!s_release) { if (!s_held) s_release = 1; p = 0; }
    static int combo_was;
    int combo = bbs_input_combo(), closing = combo && !combo_was && s_release;
    combo_was = combo;
    if (closing || settings_input(&s_ingame_row, p, x0, y0)) {
        s_ingame = 0;
        return 0;
    }
    settings_draw(&c, s_ingame_row, "PAUSE", "LANJUT MAIN");
    bbs_dk_show(px, PANEL_W, PANEL_H, x0, y0, 1);
    return 1;
}

/* ---- FPS ---------------------------------------------------------------------- */
int bbs_ui_fps(double fps, int scale, const uint32_t **out, int *w, int *h)
{
    static uint32_t px[320 * 48];
    static char was[32];
    static int width;
    settings_load();
    if (!s_set.fps) return 0;
    char s[32];
    snprintf(s, sizeof s, "FPS %.0f  %dP", fps, k_res_lines[clampi(scale, 1, 5) - 1]);
    if (strcmp(s, was)) {
        snprintf(was, sizeof was, "%s", s);
        width = text_width(s, 4) + 24;
        if (width > 320) width = 320;
        Canvas c = { px, width, 48 };
        fill(&c, 0, 0, width, 48, 0xFF000000);
        text_raw(&c, 12, 10, s, 4, 0xFF60FF60);
    }
    *out = px; *w = width; *h = 48;
    return 1;
}
