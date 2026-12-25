/* Bishi Bashi Special: one controller per player.
 *
 * The game has three play stations: port 1, then taps A and B of a multitap in
 * port 2. Party mode seats 2..8 players on them in turns, and on a console the
 * pads are handed around. Here the controller of whoever's turn it is drives
 * the station (bbs_route), so everybody keeps their own.
 *
 * bbs_pad_read(slot, &word): 1 = pad present (word = PSX pad word, active low),
 * 0 = nothing plugged in this seat, -1 = not handled here (use the runtime's
 * own SDL/keyboard routing).
 *
 * Switch: a seat is a single sideways Joy-Con, a Joy-Con pair, a Pro
 * Controller or the console itself (handheld). HID reports a single Joy-Con's
 * buttons and stick in its upright orientation even with the horizontal hold
 * type (devkitPro's SDL joystick driver maps them the same way), so the
 * sideways rotation is done here.
 *
 * PC: BBS_PAD_FILE names a file of 8 little-endian uint16 pad words plus one
 * presence byte per seat, for scripted multi-player tests. BBS_PAD_FILE=@
 * presses buttons on seat 1 by frame number instead: the same game every run,
 * for performance comparisons. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef BBS_DEKO3D
#include "bbs_menu.h"
#include "host_overlay.h"
#endif

enum { P_SELECT = 1 << 0, P_START = 1 << 3, P_UP = 1 << 4, P_RIGHT = 1 << 5,
       P_DOWN = 1 << 6, P_LEFT = 1 << 7, P_L2 = 1 << 8, P_R2 = 1 << 9,
       P_L1 = 1 << 10, P_R1 = 1 << 11, P_TRIANGLE = 1 << 12,
       P_CIRCLE = 1 << 13, P_CROSS = 1 << 14, P_SQUARE = 1 << 15 };

#define BBS_SEATS 8
#define BBS_STATIONS 3

void gl_renderer_set_title_view(int mode);
#ifdef BBS_DEKO3D
void dk_renderer_set_title_view(int mode);
#else
#define dk_renderer_set_title_view(mode) ((void)0)
#endif

extern uint8_t *memory_get_ram_ptr(void);

/* Where each of the two games keeps its party state (guest RAM offsets).
 * party: +4 mode bits (bit 15 = party, bits 0-2 = players - 2), +6 players who
 * already chose a character, +12..14 player at each station (128 = nobody).
 * started: 1 from leaving the menu until the mode ends. menu: +0 = menu page,
 * 5 = character selection. sig: SetVideoMode's first word tells the games
 * apart, since both load at the same address. */
typedef struct {
    uint32_t sig, word, party, started, menu;
    uint32_t bracket;  /* knockout state (Hyper), 0 = none */
} BbsGame;
static const BbsGame k_games[] = {
    { 0x34758, 0x3C028006u, 0x878C0, 0x62689, 0x8D1C0, 0 },         /* Super */
    { 0x35B44, 0x3C028005u, 0x77BA8, 0x52381, 0x7D498, 0x805E8 },   /* Hyper */
};

/* seat[i] = controller that drives station i. */
static void bbs_route(const uint8_t *present, int seat[BBS_STATIONS])
{
    for (int i = 0; i < BBS_STATIONS; ++i) seat[i] = i;
    const uint8_t *ram = memory_get_ram_ptr();
    if (!ram) return;
    for (size_t g = 0; g < sizeof(k_games) / sizeof(k_games[0]); ++g) {
        const BbsGame *k = &k_games[g];
        uint32_t w;
        memcpy(&w, ram + k->sig, 4);
        if (w != k->word) continue;
        const uint8_t *p = ram + k->party;
        if (!(p[5] & 0x80)) return;
        int players = (p[4] & 7) + 2;
        /* Fewer controllers than players: they share, as on the console. */
        for (int i = 0; i < players; ++i)
            if (i >= BBS_SEATS || !present[i]) return;
        if (ram[k->started] == 1) {
            if (k->bracket && (p[5] & 0x40)) {
                /* Knockout: [5..12] the player in each place of the bracket,
                 * [13] and [14] the two places playing now. */
                const uint8_t *t = ram + k->bracket;
                if (t[4] != players || t[13] >= players || t[14] >= players) return;
                if (t[5 + t[13]] >= players || t[5 + t[14]] >= players) return;
                seat[0] = t[5 + t[13]];
                seat[1] = t[5 + t[14]];
                return;
            }
            for (int i = 0; i < BBS_STATIONS; ++i)
                if (p[12 + i] < players) seat[i] = p[12 + i];
        } else if (ram[k->menu] == 5 && ram[k->menu + 1] == 0 && p[6] < players) {
            seat[0] = p[6];   /* the original lets only pad 1 choose for all */
        }
        return;
    }
}

static double now_s(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}

/* True once per hold, after `down` has been held for `secs`. */
static int held_for(double *since, int down, double secs)
{
    if (!down) { *since = 0; return 0; }
    if (*since == 0) { *since = now_s(); return 0; }
    if (*since > 0 && now_s() - *since > secs) { *since = -1; return 1; }
    return 0;
}

/* Picture mode: 1 = full 16:9 (default), 2 = 4:3 with lit sides, 0 = 4:3.
 * Holding Select for a second steps through them; the choice is kept in
 * view.txt beside the program. BBS_VIEW overrides it. */
static void view_update(uint16_t held)
{
    static int view = -1;
    static double since;
    if (view < 0) {
        const char *e = getenv("BBS_VIEW");
        view = 1;
        if (e && *e) {
            view = atoi(e);
        } else {
            FILE *f = fopen("view.txt", "r");
            if (f) {
                if (fscanf(f, "%d", &view) != 1) view = 1;
                fclose(f);
            }
        }
        if (view < 0 || view > 2) view = 1;
        gl_renderer_set_title_view(view);
        dk_renderer_set_title_view(view);
    }
    if (held_for(&since, held & P_SELECT, 1.0)) {
        view = view == 1 ? 2 : view == 2 ? 0 : 1;
        gl_renderer_set_title_view(view);
        dk_renderer_set_title_view(view);
        fprintf(stderr, "[bbs] picture mode %d\n", view);
        FILE *f = fopen("view.txt", "w");
        if (f) { fprintf(f, "%d\n", view); fclose(f); }
    }
}

/* PLUS + MINUS pauses into the port's menu; nothing reaches the game until
 * every button has been let go again. 1 = keep the game's input released. */
static int menu_gate(int combo, uint16_t any)
{
#ifdef BBS_DEKO3D
    static int block = 1;    /* the press that left the main menu, too */
    if (combo && !bbs_menu_ingame_open() && psx_host_pause_push("bbs menu")) {
        bbs_menu_open_ingame();
        block = 1;
    }
    if (block && !any && !bbs_menu_ingame_open()) block = 0;
    return block;
#else
    (void)combo; (void)any;
    return 0;
#endif
}

#ifdef __SWITCH__
#include <switch.h>

static PadState s_handheld, s_npad[BBS_SEATS];
static int s_ready;

typedef struct { u64 npad; uint16_t psx; } BbsMap;

static uint16_t map_buttons(u64 b, const BbsMap *m, size_t n)
{
    uint16_t held = 0;
    for (size_t i = 0; i < n; ++i)
        if (b & m[i].npad) held |= m[i].psx;
    return held;
}
#define MAP(b, m) map_buttons((b), (m), sizeof(m) / sizeof((m)[0]))

/* Left Joy-Con, rail up: turned a quarter counter-clockwise (up -> left). */
static const BbsMap k_left[] = {
    { HidNpadButton_StickLUp, P_LEFT }, { HidNpadButton_StickLRight, P_UP },
    { HidNpadButton_StickLDown, P_RIGHT }, { HidNpadButton_StickLLeft, P_DOWN },
    { HidNpadButton_Up, P_SQUARE }, { HidNpadButton_Right, P_TRIANGLE },
    { HidNpadButton_Down, P_CIRCLE }, { HidNpadButton_Left, P_CROSS },
    { HidNpadButton_LeftSL, P_L1 }, { HidNpadButton_LeftSR, P_R1 },
    { HidNpadButton_Minus, P_START }, { HidNpadButton_StickL, P_SELECT },
};
/* Right Joy-Con, rail up: turned a quarter clockwise (up -> right). */
static const BbsMap k_right[] = {
    { HidNpadButton_StickRDown, P_LEFT }, { HidNpadButton_StickRLeft, P_UP },
    { HidNpadButton_StickRUp, P_RIGHT }, { HidNpadButton_StickRRight, P_DOWN },
    { HidNpadButton_B, P_SQUARE }, { HidNpadButton_Y, P_TRIANGLE },
    { HidNpadButton_X, P_CIRCLE }, { HidNpadButton_A, P_CROSS },
    { HidNpadButton_RightSL, P_L1 }, { HidNpadButton_RightSR, P_R1 },
    { HidNpadButton_Plus, P_START }, { HidNpadButton_StickR, P_SELECT },
};
static const BbsMap k_full[] = {
    { HidNpadButton_AnyLeft, P_LEFT }, { HidNpadButton_AnyUp, P_UP },
    { HidNpadButton_AnyRight, P_RIGHT }, { HidNpadButton_AnyDown, P_DOWN },
    { HidNpadButton_Y, P_SQUARE }, { HidNpadButton_X, P_TRIANGLE },
    { HidNpadButton_A, P_CIRCLE }, { HidNpadButton_B, P_CROSS },
    { HidNpadButton_L, P_L1 }, { HidNpadButton_R, P_R1 },
    { HidNpadButton_ZL, P_L2 }, { HidNpadButton_ZR, P_R2 },
    { HidNpadButton_Plus, P_START }, { HidNpadButton_Minus, P_SELECT },
};

static uint16_t held_of(const PadState *p)
{
    u64 b = padGetButtons(p);
    u32 style = padGetStyleSet(p);
    if (!(style & (HidNpadStyleTag_NpadJoyDual | HidNpadStyleTag_NpadFullKey |
                   HidNpadStyleTag_NpadHandheld))) {
        if (style & HidNpadStyleTag_NpadJoyLeft) return MAP(b, k_left);
        if (style & HidNpadStyleTag_NpadJoyRight) return MAP(b, k_right);
    }
    return MAP(b, k_full);
}

/* The system's controller screen, where players pick one sideways Joy-Con
 * each. Shown when Start is held for two seconds. */
static void show_controller_screen(void)
{
    HidLaControllerSupportResultInfo info;
    HidLaControllerSupportArg arg;
    hidLaCreateControllerSupportArg(&arg);
    arg.hdr.player_count_min = 0;
    arg.hdr.player_count_max = BBS_SEATS;
    Result rc = hidLaShowControllerSupport(&info, &arg);
    fprintf(stderr, "[bbs] controller screen: 0x%x players=%d\n", rc,
            R_SUCCEEDED(rc) ? info.player_count : -1);
}

static uint16_t s_seat_held[BBS_SEATS];
static uint8_t s_seat_present[BBS_SEATS];
static int s_combo;

static void pads_poll(void)
{
    if (!s_ready) {
        s_ready = 1;
        padConfigureInput(BBS_SEATS, HidNpadStyleSet_NpadStandard);
        hidSetNpadJoyHoldType(HidNpadJoyHoldType_Horizontal);
        hidInitializeTouchScreen();
        padInitialize(&s_handheld, HidNpadIdType_Handheld);
        for (int i = 0; i < BBS_SEATS; ++i)
            padInitialize(&s_npad[i], HidNpadIdType_No1 + i);
    }
    int n = 0;
    u64 raw = 0;
    memset(s_seat_held, 0, sizeof(s_seat_held));
    memset(s_seat_present, 0, sizeof(s_seat_present));
    /* The console's own controls are player 1; wireless controllers follow. */
    padUpdate(&s_handheld);
    if (padIsConnected(&s_handheld)) {
        s_seat_held[0] = held_of(&s_handheld);
        s_seat_present[0] = 1;
        raw |= padGetButtons(&s_handheld);
        n = 1;
    }
    for (int i = 0; i < BBS_SEATS; ++i) {
        padUpdate(&s_npad[i]);
        if (i + n >= BBS_SEATS || !padIsConnected(&s_npad[i])) continue;
        s_seat_held[i + n] = held_of(&s_npad[i]);
        s_seat_present[i + n] = 1;
        raw |= padGetButtons(&s_npad[i]);
    }
    s_combo = (raw & HidNpadButton_Plus) && (raw & HidNpadButton_Minus);
}

static uint16_t held_any(void)
{
    uint16_t any = 0;
    for (int i = 0; i < BBS_SEATS; ++i) any |= s_seat_held[i];
    return any;
}

uint16_t bbs_input_ui(void) { pads_poll(); return held_any(); }
int bbs_input_combo(void) { return s_combo; }

int bbs_pad_read(int slot, uint16_t *word)
{
    static int seat[BBS_STATIONS];
    static double start_since;
    static int last_count = -1, gated;
    if (slot < 0 || slot >= BBS_STATIONS) return 0;
    if (slot == 0) {
        pads_poll();
        int count = 0;
        for (int i = 0; i < BBS_SEATS; ++i) count += s_seat_present[i];
        if (count != last_count) {
            last_count = count;
            fprintf(stderr, "[bbs] %d controller(s) connected\n", count);
        }
        uint16_t any = held_any();
        gated = menu_gate(s_combo, any);
        view_update(gated ? 0 : any);
        if (held_for(&start_since, !gated && (any & P_START), 2.0)) show_controller_screen();
        bbs_route(s_seat_present, seat);
    }
    *word = gated ? 0xFFFF : (uint16_t)~s_seat_held[seat[slot]];
    return s_seat_present[seat[slot]];
}

#else /* PC */

/* The tests' pad file, all seats together. */
uint16_t bbs_input_ui(void)
{
    const char *path = getenv("BBS_PAD_FILE");
    uint8_t t[BBS_SEATS * 3];
    static uint16_t last;
    FILE *f = path && *path != '@' ? fopen(path, "rb") : NULL;
    if (f) {
        if (fread(t, 1, sizeof(t), f) == sizeof(t)) {
            last = 0;
            for (int i = 0; i < BBS_SEATS; ++i)
                if (t[BBS_SEATS * 2 + i]) last |= (uint16_t)~(t[i * 2] | t[i * 2 + 1] << 8);
        }
        fclose(f);
    }
    return last;
}
int bbs_input_combo(void)
{
    uint16_t h = bbs_input_ui();
    return (h & P_START) && (h & P_SELECT);
}

int bbs_pad_read(int slot, uint16_t *word)
{
    static int state;            /* 0 = unknown, 1 = file, 2 = off */
    static uint8_t raw[BBS_SEATS * 3];
    static const char *path;
    static int seat[BBS_STATIONS];
    static int gated;
    if (!state) {
        path = getenv("BBS_PAD_FILE");
        state = path && *path ? 1 : 2;
    }
    if (state == 2) return -1;
    if (slot < 0 || slot >= BBS_STATIONS) return 0;
    if (slot == 0) {
        FILE *f = *path == '@' ? NULL : fopen(path, "rb");
        if (*path == '@') {
            static uint32_t polls;
            static const uint16_t press[8] = { P_CROSS, P_CROSS, P_CROSS, P_START, P_CIRCLE, P_TRIANGLE, P_SQUARE, P_CROSS };
            uint32_t n = polls++, h = (n / 12u) * 2654435761u >> 29;
            /* BBS_DUMP=prefix: all of VRAM every 500 frames, to compare renderers. */
            const char *dump = getenv("BBS_DUMP");
            if (dump && n && n % 500u == 0) {
                extern void gr_vram_transfer_out(int x, int y, int w, int h, uint16_t *data);
                static uint16_t vram[1024 * 512];
                char name[256];
                snprintf(name, sizeof(name), "%s_%05u.raw", dump, n);
                gr_vram_transfer_out(0, 0, 1024, 512, vram);
                FILE *o = fopen(name, "wb");
                if (o) { fwrite(vram, 2, 1024 * 512, o); fclose(o); }
            }
            uint16_t w = n % 12u < 5 ? (uint16_t)~press[n < 1500 ? 0 : h] : 0xFFFF;
            memset(raw, 0xFF, BBS_SEATS * 2);
            memset(raw + BBS_SEATS * 2, 0, BBS_SEATS);
            raw[0] = (uint8_t)w; raw[1] = (uint8_t)(w >> 8); raw[BBS_SEATS * 2] = 1;
        }
        if (f) {
            uint8_t t[sizeof(raw)];
            if (fread(t, 1, sizeof(t), f) == sizeof(t)) memcpy(raw, t, sizeof(t));
            fclose(f);
        }
        uint16_t any = 0;
        for (int i = 0; i < BBS_SEATS; ++i)
            if (raw[BBS_SEATS * 2 + i]) any |= (uint16_t)~(raw[i * 2] | raw[i * 2 + 1] << 8);
        gated = menu_gate((any & P_START) && (any & P_SELECT), any);
        view_update(gated ? 0 : any);
        bbs_route(raw + BBS_SEATS * 2, seat);
    }
    int s = seat[slot];
    *word = gated ? 0xFFFF : (uint16_t)(raw[s * 2] | raw[s * 2 + 1] << 8);
    return raw[BBS_SEATS * 2 + s] != 0;
}
#endif
