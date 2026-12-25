/* deko3d renderer for the Switch: the console's own GPU library, no OpenGL.
 *
 * It takes the place of psxrecomp's Vulkan backend (gpu_vk_renderer.c) and
 * exports the same entry points, so the runtime's "renderer 2" is Vulkan on a
 * PC and deko3d here. The model is that backend's: PS1 VRAM lives on the GPU as
 *   s_hr   RGBA8, 1024x512 times the internal scale, what primitives draw into
 *          (alpha = bit 15);
 *   s_raw  R16_UINT, 1024x512, the exact 1555 words that textures and CLUTs are
 *          fetched from; pack_flush() brings it up to date from s_hr before a
 *          primitive samples what was drawn;
 *   s_ds   stencil = bit 15, for GP0(E6h)'s "check mask". Kept only from the
 *          first primitive that asks for the check: until then nothing reads
 *          it, and keeping it would draw every textured batch twice.
 * CPU writes gather in s_up_rects and go up in one batch.
 *
 * deko3d rules this file follows: at most LIST_DRAWS draws a command list;
 * memory is reused only once its frame's fence has passed; copies sit between
 * full barriers that also drop the L2 cache; everything bound is bound again
 * after a list is submitted. */
#include <switch.h>
#include <deko3d.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gpu.h"
#include "gpu_render.h"
#include "gpu_sw_renderer.h"
#include "gpu_vk_renderer.h"
#include "host_osd.h"
#include "gpu_uv.h"
#include "bbs_dk.h"
#include "bbs_menu.h"

#define VRAM_W 1024
#define VRAM_H 512
#define SCREEN_W 1920
#define SCREEN_H 1080
#define FRAMES 3
#define SCREENS 3
#define LIST_DRAWS 32
#define DATA_SLICE (12u << 20)     /* vertices and uploads, a frame */
#define CMD_SLICE  (4u << 20)      /* commands, a frame */
#define CMD_PIECE  (128u << 10)

int psx_netplay_active(void);

/* ---- shaders (switch/deko3d, compiled by uam) --------------------------- */
#define DKSH(sym, file) \
    __asm__(".pushsection .rodata." #sym ",\"a\",%progbits\n.balign 256\n" \
            ".global dksh_" #sym "\n.global dksh_" #sym "_end\n" \
            "dksh_" #sym ":\n.incbin \"" file "\"\ndksh_" #sym "_end:\n.popsection\n"); \
    extern const uint8_t dksh_##sym[], dksh_##sym##_end[];
DKSH(geo_v, "geo_vert.dksh")
DKSH(geo_f, "geo_frag.dksh")
DKSH(tex_v, "tex_vert.dksh")
DKSH(tex_f, "tex_frag.dksh")
DKSH(blit_v, "blit_vert.dksh")
DKSH(blit_f, "blit_frag.dksh")
DKSH(pack_f, "pack_frag.dksh")
DKSH(present_v, "present_vert.dksh")
DKSH(present_f, "present_frag.dksh")
DKSH(ambient_f, "ambient_frag.dksh")

enum { PROG_GEO, PROG_TEX, PROG_BLIT, PROG_PACK, PROG_PRESENT, PROG_AMBIENT, PROGS };
static DkShader s_vs[PROGS], s_fs[PROGS];

typedef struct {               /* the shaders' uniform block (std140) */
    float   xf[4];
    int32_t key[4], twin[4], rect[4], src[4];
    float   uv[4], clampr[4];
} Uniforms;

/* ---- device, frame memory ----------------------------------------------- */
static DkDevice   s_dev;
static DkQueue    s_queue;
static DkCmdBuf   s_cmd;
static DkMemBlock s_code_mem, s_cmd_mem, s_data_mem, s_misc_mem, s_read_mem, s_image_mem, s_screen_mem;
static uint8_t   *s_data_cpu;
static DkGpuAddr  s_data_gpu, s_ubo;
static uint32_t   s_data_used, s_cmd_used, s_frame;
static DkFence    s_fence[FRAMES];
static int        s_fence_set[FRAMES];
static DkSwapchain s_swapchain;
static DkImage    s_screen[SCREENS];
static int        s_ctx_ok, s_failed;
/* s_alloc: the size the VRAM images have. s_scale: the size being drawn, a
 * corner of them, which the menu and dynamic resolution change while running. */
static int        s_scale = 1, s_alloc = 1, s_texfilter, s_title_view = 1;
static const uint32_t *s_layer;          /* a menu to draw over this frame */
static int        s_layer_w, s_layer_h, s_layer_x, s_layer_y;
static struct { int img, iw, ih, sx, sy, sw, sh, linear, native_h, force_4_3; } s_last = { .img = -1 };
static struct { u64 since, wait_base; uint32_t frames; int level, good, hold; double fps; } s_dyn = { .hold = 10 };
static int        s_aspect_num = 4, s_aspect_den = 3;
static uint16_t  *s_vram;

/* Per-second counts for the log: what a slow or wrong run is read by. */
static struct { uint32_t frames, draws, lists, packs, uploads, copies, reads, syncs; u64 since, wait; } s_stat;

enum { IMG_RAW, IMG_HR, IMG_UP, IMG_SCRATCH, IMG_CPU, IMG_OSD, IMG_AMB0, IMG_AMB1, IMG_AMB2, IMG_DS, IMGS };
static DkImage s_img[IMGS];
static const uint16_t k_amb[3][2] = { { 320, 240 }, { 80, 60 }, { 20, 15 } };
#define CPU_IMG_W 2048
#define CPU_IMG_H 1024

static void dk_log(const char *msg) { fprintf(stderr, "[deko3d] %s\n", msg); }

static void dk_debug(void *user, const char *context, DkResult result, const char *message)
{
    (void)user;
    fprintf(stderr, "[deko3d] %s: %s (%d)\n", context, message ? message : "", (int)result);
    if (result != DkResult_Success) s_failed = 1;
}

static uint32_t align_up(uint32_t v, uint32_t a) { return (v + a - 1) & ~(a - 1); }

static DkMemBlock mem_make(uint32_t size, uint32_t flags)
{
    DkMemBlockMaker m;
    dkMemBlockMakerDefaults(&m, s_dev, align_up(size, DK_MEMBLOCK_ALIGNMENT));
    m.flags = flags;
    return dkMemBlockCreate(&m);
}

/* Commands are recorded into the frame's slice, a piece at a time. The last 16
 * bytes of a piece are kept back: dkCmdBufBindVtxBuffers writes one word more
 * than it reserves. */
static void cmd_more(void *user, DkCmdBuf cmd, size_t min)
{
    (void)user;
    uint32_t size = align_up(min + 16 > CMD_PIECE ? (uint32_t)min + 16 : CMD_PIECE, 256);
    if (s_cmd_used + size > CMD_SLICE) {
        dk_log("a frame's commands do not fit");
        s_failed = 1;
        s_cmd_used = 0;      /* the frame is lost, not the program */
    }
    dkCmdBufAddMemory(cmd, s_cmd_mem, s_frame * CMD_SLICE + s_cmd_used, size - 16);
    s_cmd_used += size;
}

/* ---- what is bound in the open list -------------------------------------- */
enum { TARGET_NONE = -1, TARGET_VRAM = 0, TARGET_VRAM_DS, TARGET_RAW, TARGET_SCREEN, TARGET_AMB };
static struct {
    int target, prog, blend, stencil, colour, tex, vstride;
    int sx, sy, sw, sh;
} s_b;
static int s_list_draws;

static void bound_reset(void)
{
    s_b.target = TARGET_NONE;
    s_b.prog = s_b.blend = s_b.stencil = s_b.colour = s_b.tex = s_b.vstride = -1;
    s_b.sx = s_b.sy = s_b.sw = s_b.sh = -1;
    s_list_draws = 0;
}

static void list_begin(void)
{
    DkRasterizerState rs;
    DkMultisampleState ms;
    DkBufExtents ub = { s_ubo, align_up(sizeof(Uniforms), DK_UNIFORM_BUF_ALIGNMENT) };
    bound_reset();
    dkRasterizerStateDefaults(&rs);
    rs.cullMode = DkFace_None;
    dkMultisampleStateDefaults(&ms);
    dkCmdBufBindRasterizerState(s_cmd, &rs);
    dkCmdBufBindMultisampleState(s_cmd, &ms);
    dkCmdBufBindUniformBuffers(s_cmd, DkStage_Vertex, 0, &ub, 1);
    dkCmdBufBindUniformBuffers(s_cmd, DkStage_Fragment, 0, &ub, 1);
    dkCmdBufBindImageDescriptorSet(s_cmd, s_ubo + 0x400, IMGS);
    dkCmdBufBindSamplerDescriptorSet(s_cmd, s_ubo + 0x800, 2);
}

static void list_submit(void)
{
    dkQueueSubmitCommands(s_queue, dkCmdBufFinishList(s_cmd));
    s_stat.lists++;
}

static void note_draw(void)
{
    s_stat.draws++;
    if (++s_list_draws >= LIST_DRAWS) { list_submit(); list_begin(); }
}

/* The frame's slices start over; its fence has passed or the queue is idle. */
static void slices_restart(void)
{
    s_cmd_used = 0;
    s_data_used = 0;
    /* Clear only rewinds to the piece the buffer already had, so hand it one
     * of this frame's at once. */
    dkCmdBufClear(s_cmd);
    cmd_more(NULL, s_cmd, 0);
    /* The CPU rewrites memory the GPU may still hold in its caches. */
    dkCmdBufBarrier(s_cmd, DkBarrier_Full,
                    DkInvalidateFlags_Image | DkInvalidateFlags_Shader | DkInvalidateFlags_L2Cache);
    list_begin();
}

static void gpu_sync(void)
{
    u64 t = armGetSystemTick();
    list_submit();
    dkQueueWaitIdle(s_queue);
    s_stat.syncs++;
    s_stat.wait += armGetSystemTick() - t;
    slices_restart();
}

static void frame_end(void)
{
    dkQueueSignalFence(s_queue, &s_fence[s_frame], true);
    dkQueueFlush(s_queue);
    s_fence_set[s_frame] = 1;
    s_frame = (s_frame + 1) % FRAMES;
    if (s_fence_set[s_frame]) {
        u64 t = armGetSystemTick();
        dkFenceWait(&s_fence[s_frame], -1);
        s_fence_set[s_frame] = 0;
        s_stat.wait += armGetSystemTick() - t;
    }
    slices_restart();
}

/* ---- images -------------------------------------------------------------- */
static void view_of(DkImageView *v, int img) { dkImageViewDefaults(v, &s_img[img]); }

static uint64_t layout_make(DkImageLayout *l, DkImageFormat fmt, uint32_t w, uint32_t h, uint32_t flags)
{
    DkImageLayoutMaker m;
    dkImageLayoutMakerDefaults(&m, s_dev);
    m.flags = flags;
    m.format = fmt;
    m.dimensions[0] = w;
    m.dimensions[1] = h;
    dkImageLayoutInitialize(l, &m);
    uint32_t a = dkImageLayoutGetAlignment(l);
    return (dkImageLayoutGetSize(l) + a - 1) & ~(uint64_t)(a - 1);
}

static int create_images(void)
{
    const uint32_t R = DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine, C = DkImageFlags_HwCompression;
    const uint32_t W = VRAM_W * s_alloc, H = VRAM_H * s_alloc;
    const struct { DkImageFormat fmt; uint32_t w, h, flags; } d[IMGS] = {
        [IMG_RAW]     = { DkImageFormat_R16_Uint, VRAM_W, VRAM_H, R },
        [IMG_HR]      = { DkImageFormat_RGBA8_Unorm, W, H, R | C },
        [IMG_UP]      = { DkImageFormat_RGBA8_Unorm, VRAM_W, VRAM_H, DkImageFlags_Usage2DEngine },
        [IMG_SCRATCH] = { DkImageFormat_RGBA8_Unorm, W, H, R | C },
        [IMG_CPU]     = { DkImageFormat_BGRA8_Unorm, CPU_IMG_W, CPU_IMG_H, DkImageFlags_Usage2DEngine },
        [IMG_OSD]     = { DkImageFormat_BGRA8_Unorm, SCREEN_W, SCREEN_H, DkImageFlags_Usage2DEngine },
        [IMG_AMB0]    = { DkImageFormat_RGBA8_Unorm, k_amb[0][0], k_amb[0][1], R },
        [IMG_AMB1]    = { DkImageFormat_RGBA8_Unorm, k_amb[1][0], k_amb[1][1], R },
        [IMG_AMB2]    = { DkImageFormat_RGBA8_Unorm, k_amb[2][0], k_amb[2][1], R },
        [IMG_DS]      = { DkImageFormat_Z24S8, W, H, DkImageFlags_UsageRender | C },
    };
    DkImageLayout l[IMGS], sl;
    uint64_t size[IMGS], offset[IMGS], total = 0;
    for (int i = 0; i < IMGS; ++i) {
        size[i] = layout_make(&l[i], d[i].fmt, d[i].w, d[i].h, d[i].flags);
        uint32_t a = dkImageLayoutGetAlignment(&l[i]);
        total = (total + a - 1) & ~(uint64_t)(a - 1);
        offset[i] = total;
        total += size[i];
    }
    s_image_mem = mem_make((uint32_t)total, DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image);
    if (!s_image_mem) return 0;
    DkImageDescriptor *id = (DkImageDescriptor *)((uint8_t *)dkMemBlockGetCpuAddr(s_misc_mem) + 0x400);
    for (int i = 0; i < IMGS; ++i) {
        DkImageView v;
        dkImageInitialize(&s_img[i], &l[i], s_image_mem, (uint32_t)offset[i]);
        view_of(&v, i);
        if (i != IMG_DS) dkImageDescriptorInitialize(&id[i], &v, false, false);
    }
    uint64_t ssize = layout_make(&sl, DkImageFormat_RGBA8_Unorm, SCREEN_W, SCREEN_H,
                                 DkImageFlags_UsageRender | DkImageFlags_UsagePresent |
                                 DkImageFlags_Usage2DEngine | DkImageFlags_HwCompression);
    s_screen_mem = mem_make((uint32_t)(ssize * SCREENS), DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image);
    if (!s_screen_mem) return 0;
    const DkImage *list[SCREENS];
    for (int i = 0; i < SCREENS; ++i) {
        dkImageInitialize(&s_screen[i], &sl, s_screen_mem, (uint32_t)(ssize * i));
        list[i] = &s_screen[i];
    }
    nwindowSetDimensions(nwindowGetDefault(), SCREEN_W, SCREEN_H);
    DkSwapchainMaker sm;
    dkSwapchainMakerDefaults(&sm, s_dev, nwindowGetDefault(), list, SCREENS);
    s_swapchain = dkSwapchainCreate(&sm);
    if (!s_swapchain) return 0;
    dkSwapchainSetSwapInterval(s_swapchain, 1);
    fprintf(stderr, "[deko3d] VRAM %ux%u (%dx), %u MB of images, screen %dx%d\n", (unsigned)W, (unsigned)H,
            s_scale, (unsigned)((total + ssize * SCREENS) >> 20), SCREEN_W, SCREEN_H);
    return 1;
}

static int create_shaders(void)
{
    const struct { DkShader *sh; const uint8_t *a, *z; } t[] = {
        { &s_vs[PROG_GEO], dksh_geo_v, dksh_geo_v_end },   { &s_fs[PROG_GEO], dksh_geo_f, dksh_geo_f_end },
        { &s_vs[PROG_TEX], dksh_tex_v, dksh_tex_v_end },   { &s_fs[PROG_TEX], dksh_tex_f, dksh_tex_f_end },
        { &s_vs[PROG_BLIT], dksh_blit_v, dksh_blit_v_end }, { &s_fs[PROG_BLIT], dksh_blit_f, dksh_blit_f_end },
        { &s_vs[PROG_PACK], dksh_blit_v, dksh_blit_v_end }, { &s_fs[PROG_PACK], dksh_pack_f, dksh_pack_f_end },
        { &s_vs[PROG_PRESENT], dksh_present_v, dksh_present_v_end },
        { &s_fs[PROG_PRESENT], dksh_present_f, dksh_present_f_end },
        { &s_vs[PROG_AMBIENT], dksh_present_v, dksh_present_v_end },
        { &s_fs[PROG_AMBIENT], dksh_ambient_f, dksh_ambient_f_end },
    };
    uint32_t size = 0, at = 0;
    for (size_t i = 0; i < sizeof t / sizeof t[0]; ++i)
        size += align_up((uint32_t)(t[i].z - t[i].a), DK_SHADER_CODE_ALIGNMENT);
    s_code_mem = mem_make(size + DK_SHADER_CODE_UNUSABLE_SIZE,
                          DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Code);
    if (!s_code_mem) return 0;
    for (size_t i = 0; i < sizeof t / sizeof t[0]; ++i) {
        DkShaderMaker m;
        memcpy((uint8_t *)dkMemBlockGetCpuAddr(s_code_mem) + at, t[i].a, (size_t)(t[i].z - t[i].a));
        dkShaderMakerDefaults(&m, s_code_mem, at);
        dkShaderInitialize(t[i].sh, &m);
        if (!dkShaderIsValid(t[i].sh)) { dk_log("a shader is not valid"); return 0; }
        at += align_up((uint32_t)(t[i].z - t[i].a), DK_SHADER_CODE_ALIGNMENT);
    }
    return 1;
}

/* ---- draw state ---------------------------------------------------------- */
typedef struct { float x, y, r, g, b, a; } Vert;
typedef struct { float v[19]; } TexVert;

static int s_stencil_live;    /* the stencil mirrors bit 15 (see the top) */

static void bind_target(int target)
{
    DkImageView c, d;
    uint32_t w = VRAM_W * s_scale, h = VRAM_H * s_scale;
    if (s_b.target == target) return;
    const DkImageView *cv = &c;
    if (target == TARGET_RAW) {
        view_of(&c, IMG_RAW);
        w = VRAM_W; h = VRAM_H;
        dkCmdBufBindRenderTargets(s_cmd, &cv, 1, NULL);
    } else {
        view_of(&c, IMG_HR);
        view_of(&d, IMG_DS);
        dkCmdBufBindRenderTargets(s_cmd, &cv, 1, target == TARGET_VRAM_DS ? &d : NULL);
    }
    DkViewport vp = { 0.0f, 0.0f, (float)w, (float)h, 0.0f, 1.0f };
    dkCmdBufSetViewports(s_cmd, 0, &vp, 1);
    s_b.target = target;
    s_b.sw = -1;
}

static void bind_vram(void) { bind_target(s_stencil_live ? TARGET_VRAM_DS : TARGET_VRAM); }

/* Target pixels. */
static void scissor(int x, int y, int w, int h)
{
    if (w < 0) w = 0;
    if (h < 0) h = 0;
    if (s_b.sx == x && s_b.sy == y && s_b.sw == w && s_b.sh == h) return;
    DkScissor sc = { (uint32_t)x, (uint32_t)y, (uint32_t)w, (uint32_t)h };
    dkCmdBufSetScissors(s_cmd, 0, &sc, 1);
    s_b.sx = x; s_b.sy = y; s_b.sw = w; s_b.sh = h;
}

static void scissor_vram(int x0, int y0, int x1, int y1)      /* native, inclusive */
{
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > VRAM_W - 1) x1 = VRAM_W - 1;
    if (y1 > VRAM_H - 1) y1 = VRAM_H - 1;
    scissor(x0 * s_scale, y0 * s_scale, (x1 - x0 + 1) * s_scale, (y1 - y0 + 1) * s_scale);
}

static void bind_program(int prog)
{
    if (s_b.prog == prog) return;
    const DkShader *sh[2] = { &s_vs[prog], &s_fs[prog] };
    dkCmdBufBindShaders(s_cmd, DkStageFlag_GraphicsMask, sh, 2);
    s_b.prog = prog;
    s_b.vstride = -1;
}

#define ATTR(off, n) { .bufferId = 0, .isFixed = 0, .offset = (off), \
                       .size = DkVtxAttribSize_##n##x32, .type = DkVtxAttribType_Float, .isBgra = 0 }
static void bind_vertices(int stride)
{
    static const DkVtxAttribState geo[] = { ATTR(0, 2), ATTR(8, 4) };
    static const DkVtxAttribState tex[] = { ATTR(0, 2), ATTR(8, 2), ATTR(16, 4), ATTR(32, 2), ATTR(40, 2),
                                            ATTR(48, 1), ATTR(52, 1), ATTR(56, 4), ATTR(72, 1) };
    if (s_b.vstride == stride) return;
    if (!stride) {
        dkCmdBufBindVtxAttribState(s_cmd, NULL, 0);
    } else {
        DkVtxBufferState bs = { (uint32_t)stride, 0 };
        DkBufExtents be = { s_data_gpu + (uint64_t)s_frame * DATA_SLICE, DATA_SLICE };
        if (stride == (int)sizeof(Vert)) dkCmdBufBindVtxAttribState(s_cmd, geo, 2);
        else dkCmdBufBindVtxAttribState(s_cmd, tex, 9);
        dkCmdBufBindVtxBufferState(s_cmd, &bs, 1);
        dkCmdBufBindVtxBuffers(s_cmd, 0, &be, 1);
    }
    s_b.vstride = stride;
}

static void bind_texture(int img, int linear)
{
    int key = img * 2 + linear;
    if (s_b.tex == key) return;
    DkResHandle h = dkMakeTextureHandle((uint32_t)img, (uint32_t)linear);
    dkCmdBufBindTextures(s_cmd, DkStage_Fragment, 0, &h, 1);
    s_b.tex = key;
}

/* blend: 0 = off, 1..4 = the PS1's modes 0..3. Alpha is always replaced. */
static void bind_blend(int blend)
{
    if (s_b.blend == blend) return;
    DkColorState cs;
    dkColorStateDefaults(&cs);
    dkColorStateSetBlendEnable(&cs, 0, blend != 0);
    dkCmdBufBindColorState(s_cmd, &cs);
    if (blend) {
        DkBlendState bs;
        dkBlendStateDefaults(&bs);
        dkBlendStateSetOps(&bs, blend == 3 ? DkBlendOp_RevSub : DkBlendOp_Add, DkBlendOp_Add);
        dkBlendStateSetFactors(&bs,
            blend == 1 || blend == 4 ? DkBlendFactor_ConstAlpha : DkBlendFactor_One,
            blend == 1 ? DkBlendFactor_ConstAlpha : DkBlendFactor_One,
            DkBlendFactor_One, DkBlendFactor_Zero);
        dkCmdBufBindBlendStates(s_cmd, 0, &bs, 1);
        float k = blend == 4 ? 0.25f : 0.5f;
        dkCmdBufSetBlendConst(s_cmd, k, k, k, k);
    }
    s_b.blend = blend;
}

static void bind_colour_write(int on)
{
    if (s_b.colour == on) return;
    DkColorWriteState cw;
    dkColorWriteStateDefaults(&cw);
    dkColorWriteStateSetMask(&cw, 0, on ? DkColorMask_RGBA : 0);
    dkCmdBufBindColorWriteState(s_cmd, &cw);
    s_b.colour = on;
}

/* check = 0: stencil takes `write`. check = 1: draw where it is 0, and set it
 * when `write` (bit 15 of what is written). */
static void bind_mask(int check, int write)
{
    int key = !s_stencil_live ? 4 : !check ? write : 2 + write;
    if (s_b.stencil == key) return;
    DkDepthStencilState ds;
    dkDepthStencilStateDefaults(&ds);
    ds.depthTestEnable = 0;
    ds.depthWriteEnable = 0;
    ds.stencilTestEnable = key != 4;
    if (key != 4) {
        DkCompareOp cmp = check ? DkCompareOp_Equal : DkCompareOp_Always;
        DkStencilOp pass = !check ? DkStencilOp_Replace : write ? DkStencilOp_Invert : DkStencilOp_Keep;
        ds.stencilFrontFailOp = ds.stencilBackFailOp = DkStencilOp_Keep;
        ds.stencilFrontDepthFailOp = ds.stencilBackDepthFailOp = pass;
        ds.stencilFrontPassOp = ds.stencilBackPassOp = pass;
        ds.stencilFrontCompareOp = ds.stencilBackCompareOp = cmp;
    }
    dkCmdBufBindDepthStencilState(s_cmd, &ds);
    if (key != 4) dkCmdBufSetStencil(s_cmd, DkFace_FrontAndBack, 1, check ? 0 : (uint8_t)write, 1);
    s_b.stencil = key;
}

static float px_shift(void) { return 0.5f / (float)s_scale - 1.0f / 64.0f; }

static void push(const Uniforms *u)
{
    dkCmdBufPushConstants(s_cmd, s_ubo, align_up(sizeof(Uniforms), DK_UNIFORM_BUF_ALIGNMENT), 0, sizeof *u, u);
}

/* ---- coherency (gpu_vk_renderer.c's rules) -------------------------------- */
typedef struct { int set, x0, y0, x1, y1; } DirtyRect;
#define UP_RECTS_MAX 64
static DirtyRect s_pack_dirty, s_up_rects[UP_RECTS_MAX], s_geo_bbox;
static int s_up_nrects, s_gpu_dirty;

static int s_da_x1, s_da_y1, s_da_x2 = VRAM_W - 1, s_da_y2 = VRAM_H - 1;
static int s_semi_en, s_semi_mode, s_mask_set, s_mask_check;
static int s_tw[4];
static int s_mod_r = 128, s_mod_g = 128, s_mod_b = 128, s_mod_raw;
static int s_pc_valid, s_pq_valid;
static float s_pc_x[3], s_pc_y[3], s_pq[3];

/* The open batch: vertices gather at the end of the frame's data slice. Only
 * one kind is open at a time (each kind's first primitive flushes the other). */
static Vert     *s_vmap;
static TexVert  *s_tmap;
static uint32_t  s_vcount, s_tcount, s_batch_at;
static int       s_geo_semi, s_geo_mask, s_geo_check;
static int       s_tb_semi, s_tb_mask, s_tb_check, s_tb_filter, s_tb_twin[4];

static void flush_geometry(void);
static void flush_tex_batch(void);
static void flush_cpu_upload(void);

static void rect_add(DirtyRect *r, int x0, int y0, int x1, int y1)
{
    if (x0 > x1 || y0 > y1) return;
    if (!r->set) { r->x0 = x0; r->y0 = y0; r->x1 = x1; r->y1 = y1; r->set = 1; return; }
    if (x0 < r->x0) r->x0 = x0;
    if (y0 < r->y0) r->y0 = y0;
    if (x1 > r->x1) r->x1 = x1;
    if (y1 > r->y1) r->y1 = y1;
}
static int rect_hits(const DirtyRect *r, int x0, int y0, int x1, int y1)
{
    return r->set && !(x1 < r->x0 || x0 > r->x1 || y1 < r->y0 || y0 > r->y1);
}

/* A rect the CPU wrote. Merged only when that adds no pixel it did not write:
 * the CPU's copy of anything else may be older than the GPU's. */
static void up_add(int x0, int y0, int x1, int y1)
{
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > VRAM_W - 1) x1 = VRAM_W - 1;
    if (y1 > VRAM_H - 1) y1 = VRAM_H - 1;
    if (x0 > x1 || y0 > y1) return;
    for (int i = 0; i < s_up_nrects; ++i) {
        DirtyRect *r = &s_up_rects[i];
        if (x0 >= r->x0 && x1 <= r->x1 && y0 >= r->y0 && y1 <= r->y1) return;
        if (x0 <= r->x0 && x1 >= r->x1 && y0 <= r->y0 && y1 >= r->y1) {
            r->x0 = x0; r->y0 = y0; r->x1 = x1; r->y1 = y1;
            return;
        }
        if (y0 == r->y0 && y1 == r->y1 && x0 <= r->x1 + 1 && x1 >= r->x0 - 1) {
            if (x0 < r->x0) r->x0 = x0;
            if (x1 > r->x1) r->x1 = x1;
            return;
        }
        if (x0 == r->x0 && x1 == r->x1 && y0 <= r->y1 + 1 && y1 >= r->y0 - 1) {
            if (y0 < r->y0) r->y0 = y0;
            if (y1 > r->y1) r->y1 = y1;
            return;
        }
    }
    if (s_up_nrects >= UP_RECTS_MAX) flush_cpu_upload();
    DirtyRect *r = &s_up_rects[s_up_nrects++];
    r->x0 = x0; r->y0 = y0; r->x1 = x1; r->y1 = y1; r->set = 1;
}

static void up_add_transfer(int x, int y, int w, int h)       /* wraps, like GP0(A0h) */
{
    x &= VRAM_W - 1; y &= VRAM_H - 1;
    if (w > VRAM_W) w = VRAM_W;
    if (h > VRAM_H) h = VRAM_H;
    if (w <= 0 || h <= 0) return;
    int w1 = w, w2 = 0, h1 = h, h2 = 0;
    if (x + w > VRAM_W) { w1 = VRAM_W - x; w2 = w - w1; }
    if (y + h > VRAM_H) { h1 = VRAM_H - y; h2 = h - h1; }
    up_add(x, y, x + w1 - 1, y + h1 - 1);
    if (w2) up_add(0, y, w2 - 1, y + h1 - 1);
    if (h2) up_add(x, 0, x + w1 - 1, h2 - 1);
    if (w2 && h2) up_add(0, 0, w2 - 1, h2 - 1);
}

/* Room in the frame's data slice for an upload; no batch may be open. */
static uint32_t data_take(uint32_t size)
{
    s_data_used = align_up(s_data_used, 256);      /* see batch_start */
    if (s_data_used + size > DATA_SLICE) gpu_sync();
    uint32_t at = s_data_used;
    s_data_used += size;
    return at;
}
static uint8_t *data_cpu(uint32_t at) { return s_data_cpu + (size_t)s_frame * DATA_SLICE + at; }
static DkGpuAddr data_gpu(uint32_t at) { return s_data_gpu + (uint64_t)s_frame * DATA_SLICE + at; }

static void copy_barrier(void)
{
    dkCmdBufBarrier(s_cmd, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_L2Cache);
}
/* What was drawn may now be read as a texture. */
static void read_barrier(void) { dkCmdBufBarrier(s_cmd, DkBarrier_Fragments, DkInvalidateFlags_Image); }

static void copy_up(uint32_t at, int img, int x, int y, int w, int h)
{
    DkImageView v;
    DkCopyBuf from = { data_gpu(at), 0, 0 };
    DkImageRect to = { (uint32_t)x, (uint32_t)y, 0, (uint32_t)w, (uint32_t)h, 1 };
    view_of(&v, img);
    dkCmdBufCopyBufferToImage(s_cmd, &from, &v, &to, 0);
}

static void draw_quad(void) { dkCmdBufDraw(s_cmd, DkPrimitive_Triangles, 6, 1, 0, 0); note_draw(); }

/* A native rect from `img` into the scaled picture. div: native source = scale,
 * scaled source = 1. plain: a CPU upload, which mask settings do not touch. */
static void blit_draws(int x, int y, int w, int h, int img, int div, int sox, int soy, int plain, int stencil_only)
{
    Uniforms u = { .xf = { px_shift(), 0.0f, 1.0f / (float)div, (float)s_scale },
                   .rect = { x, y, x + w, y + h }, .src = { sox, soy } };
    int check = plain ? 0 : s_mask_check, set = plain ? 0 : s_mask_set;
    u.key[1] = set;
    for (int pass = 1; pass <= 2; ++pass) {
        bind_vram();
        scissor_vram(x, y, x + w - 1, y + h - 1);
        bind_program(PROG_BLIT);
        bind_vertices(0);
        bind_texture(img, 0);
        bind_blend(0);
        bind_colour_write(!stencil_only);
        bind_mask(check, pass == 2 ? 1 : set);
        u.key[0] = s_stencil_live ? pass : 0;
        push(&u);
        draw_quad();
        if (!s_stencil_live) break;      /* one pass takes every texel */
    }
}

/* The mask check is about to matter: build the stencil from the picture. */
static void stencil_start(void)
{
    DkImageView from, to;
    DkImageRect all = { 0, 0, 0, (uint32_t)(VRAM_W * s_scale), (uint32_t)(VRAM_H * s_scale), 1 };
    flush_cpu_upload(); flush_tex_batch(); flush_geometry();
    view_of(&from, IMG_HR);
    view_of(&to, IMG_SCRATCH);
    copy_barrier();
    dkCmdBufCopyImage(s_cmd, &from, &all, &to, &all, 0);
    copy_barrier();
    s_stencil_live = 1;
    s_b.stencil = -1;
    blit_draws(0, 0, VRAM_W, VRAM_H, IMG_SCRATCH, 1, 0, 0, 1, 1);
    dk_log("mask check in use: stencil on");
}

/* The scaled picture's changed part back to native words. */
static void pack_flush(void)
{
    if (!s_ctx_ok || !s_pack_dirty.set) return;
    DirtyRect r = s_pack_dirty;
    Uniforms u = { .xf = { 0.0f, 0.0f, 1.0f, 1.0f }, .key = { 0, 0, 0, s_scale },
                   .rect = { r.x0, r.y0, r.x1 + 1, r.y1 + 1 } };
    s_pack_dirty.set = 0;
    s_stat.packs++;
    read_barrier();
    bind_target(TARGET_RAW);
    scissor(r.x0, r.y0, r.x1 - r.x0 + 1, r.y1 - r.y0 + 1);
    bind_program(PROG_PACK);
    bind_vertices(0);
    bind_texture(IMG_HR, 0);
    bind_blend(0);
    bind_colour_write(1);
    DkDepthStencilState ds;
    dkDepthStencilStateDefaults(&ds);
    ds.depthTestEnable = ds.depthWriteEnable = 0;
    dkCmdBufBindDepthStencilState(s_cmd, &ds);
    s_b.stencil = -1;
    push(&u);
    draw_quad();
    read_barrier();
}

static void pack_if_sampling(int tpx, int tpy, int depth, int clx, int cly)
{
    if (!s_pack_dirty.set) return;
    int page_w = depth == 0 ? 64 : depth == 1 ? 128 : 256;
    int n = depth == 0 ? 16 : 256;
    /* A 15-bit page at the right edge goes on at x = 0. */
    if (rect_hits(&s_pack_dirty, tpx, tpy, tpx + page_w - 1, tpy + 255) ||
        (tpx + page_w > VRAM_W && rect_hits(&s_pack_dirty, 0, tpy, tpx + page_w - VRAM_W - 1, tpy + 255)) ||
        (depth <= 1 && rect_hits(&s_pack_dirty, clx, cly, clx + n - 1, cly))) {
        flush_tex_batch();
        pack_flush();
    }
}

static int upload_rects(const DirtyRect *rects, int count);

static void flush_cpu_upload(void)
{
    if (!s_up_nrects || !s_ctx_ok || !s_vram) return;
    DirtyRect all[UP_RECTS_MAX];
    int count = s_up_nrects;
    memcpy(all, s_up_rects, (size_t)count * sizeof all[0]);
    s_up_nrects = 0;
    flush_tex_batch();
    flush_geometry();
    /* As many rects at a time as a frame's memory takes (one is 3 MB at most). */
    for (int at = 0; at < count; ) at += upload_rects(all + at, count - at);
    s_gpu_dirty = 1;
}

static int upload_rects(const DirtyRect *rects, int count)
{
    uint32_t raw_at[UP_RECTS_MAX], up_at[UP_RECTS_MAX], total = 0;
    int n = 0;
    for (; n < count; ++n) {
        uint32_t px = (uint32_t)((rects[n].x1 - rects[n].x0 + 1) * (rects[n].y1 - rects[n].y0 + 1));
        uint32_t raw = align_up(px * 2, 64), up = align_up(px * 4, 64);
        if (n && total + raw + up > DATA_SLICE) break;
        raw_at[n] = total;
        up_at[n] = total + raw;
        total += raw + up;
    }
    uint32_t base = data_take(total);
    static uint32_t lut[65536];
    if (!lut[0xFFFF])
        for (uint32_t p = 0; p < 65536; ++p)
            lut[p] = (p & 31) << 3 | (p >> 5 & 31) << 11 | (p >> 10 & 31) << 19 | (p & 0x8000 ? 0xFF000000u : 0);
    copy_barrier();
    for (int i = 0; i < n; ++i) {
        int w = rects[i].x1 - rects[i].x0 + 1, h = rects[i].y1 - rects[i].y0 + 1;
        uint16_t *rd = (uint16_t *)data_cpu(base + raw_at[i]);
        uint32_t *ud = (uint32_t *)data_cpu(base + up_at[i]);
        for (int row = 0; row < h; ++row) {
            const uint16_t *src = s_vram + (size_t)(rects[i].y0 + row) * VRAM_W + rects[i].x0;
            memcpy(rd + (size_t)row * w, src, (size_t)w * 2);
            for (int c = 0; c < w; ++c) *ud++ = lut[src[c]];
        }
        copy_up(base + raw_at[i], IMG_RAW, rects[i].x0, rects[i].y0, w, h);
        copy_up(base + up_at[i], IMG_UP, rects[i].x0, rects[i].y0, w, h);
        s_stat.uploads++;
    }
    copy_barrier();
    for (int i = 0; i < n; ++i)
        blit_draws(rects[i].x0, rects[i].y0, rects[i].x1 - rects[i].x0 + 1, rects[i].y1 - rects[i].y0 + 1,
                   IMG_UP, s_scale, 0, 0, 1, 0);
    return n;
}

/* The GPU's VRAM back to the CPU's: guest reads, savestates, 24-bit frames. */
static void ensure_cpu(void)
{
    if (!s_ctx_ok || !s_gpu_dirty || !s_vram) return;
    if (psx_netplay_active()) { s_gpu_dirty = 0; return; }
    flush_cpu_upload(); flush_tex_batch(); flush_geometry();
    rect_add(&s_pack_dirty, 0, 0, VRAM_W - 1, VRAM_H - 1);
    pack_flush();
    DkImageView v;
    DkImageRect all = { 0, 0, 0, VRAM_W, VRAM_H, 1 };
    DkCopyBuf to = { dkMemBlockGetGpuAddr(s_read_mem), 0, 0 };
    view_of(&v, IMG_RAW);
    copy_barrier();
    dkCmdBufCopyImageToBuffer(s_cmd, &v, &all, &to, 0);
    copy_barrier();
    gpu_sync();
    dkMemBlockFlushCpuCache(s_read_mem, 0, VRAM_W * VRAM_H * 2);
    memcpy(s_vram, dkMemBlockGetCpuAddr(s_read_mem), VRAM_W * VRAM_H * 2);
    dkMemBlockFlushCpuCache(s_read_mem, 0, VRAM_W * VRAM_H * 2);
    s_stat.reads++;
    s_gpu_dirty = 0;
}

/* ---- untextured primitives ----------------------------------------------- */
static void flush_geometry(void)
{
    if (!s_vcount) return;
    uint32_t n = s_vcount, first = s_batch_at / sizeof(Vert);
    Uniforms u = { .xf = { px_shift(), 0.0f, 512.0f, (float)s_scale } };
    s_vcount = 0;
    s_data_used = s_batch_at + n * sizeof(Vert);
    bind_vram();
    scissor_vram(s_da_x1, s_da_y1, s_da_x2, s_da_y2);
    bind_program(PROG_GEO);
    bind_vertices(sizeof(Vert));
    bind_blend(s_geo_semi + 1);
    bind_colour_write(1);
    bind_mask(s_geo_check, s_geo_mask);
    push(&u);
    dkCmdBufDraw(s_cmd, DkPrimitive_Triangles, n, 1, first, 0);
    note_draw();
    if (s_geo_bbox.set) {
        DirtyRect *b = &s_geo_bbox;
        rect_add(&s_pack_dirty, b->x0 < s_da_x1 ? s_da_x1 : b->x0, b->y0 < s_da_y1 ? s_da_y1 : b->y0,
                 b->x1 > s_da_x2 ? s_da_x2 : b->x1, b->y1 > s_da_y2 ? s_da_y2 : b->y1);
        b->set = 0;
    }
    s_gpu_dirty = 1;
}

/* Start a batch at a multiple of its vertex size, so one buffer binding serves
 * the whole slice, and never in a cache line the GPU may already have read for
 * the batch before: it would keep seeing the line's old end. */
static void *batch_start(uint32_t stride)
{
    uint32_t at = (align_up(s_data_used, 256) + stride - 1) / stride * stride;
    if (at + 64 * stride > DATA_SLICE) { gpu_sync(); at = 0; }
    s_batch_at = at;
    return data_cpu(at);
}

static void geo_prim_begin(void)
{
    if (!s_ctx_ok) return;
    if (s_mask_check && !s_stencil_live) stencil_start();
    flush_cpu_upload();
    flush_tex_batch();
    int semi = s_semi_en ? s_semi_mode : -1;
    if (s_vcount && (semi != s_geo_semi || s_mask_set != s_geo_mask || s_mask_check != s_geo_check))
        flush_geometry();
    if (s_vcount && s_batch_at + (s_vcount + 6) * sizeof(Vert) > DATA_SLICE) flush_geometry();
    if (!s_vcount) {
        s_vmap = batch_start(sizeof(Vert));
        s_geo_semi = semi; s_geo_mask = s_mask_set; s_geo_check = s_mask_check;
    }
}

static void tri3(float ax, float ay, const float *ca, float bx, float by, const float *cb,
                 float cx, float cy, const float *cc)
{
    if (!s_ctx_ok) return;
    const float p[3][2] = { { ax, ay }, { bx, by }, { cx, cy } };
    const float *c[3] = { ca, cb, cc };
    for (int i = 0; i < 3; ++i) {
        s_vmap[s_vcount++] = (Vert){ p[i][0], p[i][1], c[i][0], c[i][1], c[i][2], (float)s_geo_mask };
        rect_add(&s_geo_bbox, (int)floorf(p[i][0]), (int)floorf(p[i][1]), (int)ceilf(p[i][0]), (int)ceilf(p[i][1]));
    }
}

static void col555(uint16_t c, float o[3])
{
    o[0] = (float)(c & 31) / 31.0f; o[1] = (float)(c >> 5 & 31) / 31.0f; o[2] = (float)(c >> 10 & 31) / 31.0f;
}
static void col888(uint32_t c, float o[3])
{
    o[0] = (float)(c & 255) / 255.0f; o[1] = (float)(c >> 8 & 255) / 255.0f; o[2] = (float)(c >> 16 & 255) / 255.0f;
}
#define PCX(i, v) (s_pc_valid ? s_pc_x[i] : (float)(v))
#define PCY(i, v) (s_pc_valid ? s_pc_y[i] : (float)(v))

static void dkb_draw_gouraud_triangle(int x0, int y0, uint16_t c0, int x1, int y1, uint16_t c1,
                                      int x2, int y2, uint16_t c2)
{
    float a[3], b[3], c[3];
    geo_prim_begin();
    col555(c0, a); col555(c1, b); col555(c2, c);
    tri3(PCX(0, x0), PCY(0, y0), a, PCX(1, x1), PCY(1, y1), b, PCX(2, x2), PCY(2, y2), c);
    s_pc_valid = s_pq_valid = 0;
}
static void dkb_draw_flat_triangle(int x0, int y0, int x1, int y1, int x2, int y2, uint16_t c)
{
    dkb_draw_gouraud_triangle(x0, y0, c, x1, y1, c, x2, y2, c);
}
static void dkb_draw_flat_rect(int x, int y, int w, int h, uint16_t c)
{
    float k[3], x0 = (float)x, y0 = (float)y, x1 = (float)(x + w), y1 = (float)(y + h);
    geo_prim_begin();
    col555(c, k);
    tri3(x0, y0, k, x1, y0, k, x1, y1, k);
    tri3(x0, y0, k, x1, y1, k, x0, y1, k);
}
static void dkb_draw_shaded_line(int x0, int y0, uint16_t c0, int x1, int y1, uint16_t c1)
{
    float a[3], b[3], dx = (float)(x1 - x0), dy = (float)(y1 - y0), len = dx * dx + dy * dy, nx = 0.5f, ny = 0.5f;
    geo_prim_begin();
    col555(c0, a); col555(c1, b);
    if (len > 0.0001f) { float il = 0.5f / sqrtf(len); nx = -dy * il; ny = dx * il; }
    float ax0 = (float)x0 + nx, ay0 = (float)y0 + ny, bx0 = (float)x0 - nx, by0 = (float)y0 - ny;
    float ax1 = (float)x1 + nx, ay1 = (float)y1 + ny, bx1 = (float)x1 - nx, by1 = (float)y1 - ny;
    tri3(ax0, ay0, a, ax1, ay1, b, bx1, by1, b);
    tri3(ax0, ay0, a, bx1, by1, b, bx0, by0, a);
}
static void dkb_draw_line(int x0, int y0, int x1, int y1, uint16_t c) { dkb_draw_shaded_line(x0, y0, c, x1, y1, c); }

/* ---- textured primitives -------------------------------------------------- */
static void flush_tex_batch(void)
{
    if (!s_tcount) return;
    uint32_t n = s_tcount, first = s_batch_at / sizeof(TexVert);
    int semi = s_tb_semi;
    Uniforms u = { .xf = { px_shift(), 0.0f, 512.0f, (float)s_scale }, .key = { 0, s_tb_mask, s_tb_filter, 0 } };
    memcpy(u.twin, s_tb_twin, sizeof u.twin);
    s_tcount = 0;
    s_data_used = s_batch_at + n * sizeof(TexVert);
    /* Opaque: every texel in one pass, in order; a second pass, only while the
     * stencil is kept, marks the texels whose bit 15 is set. Semi-transparent:
     * texels without bit 15 solid, then those with it blended. */
    for (int pass = 0; pass < 2; ++pass) {
        if (pass && semi < 0 && !s_stencil_live) break;
        bind_vram();
        scissor_vram(s_da_x1, s_da_y1, s_da_x2, s_da_y2);
        bind_program(PROG_TEX);
        bind_vertices(sizeof(TexVert));
        bind_texture(IMG_RAW, 0);
        bind_blend(pass ? semi + 1 : 0);
        bind_colour_write(!pass || semi >= 0);
        bind_mask(s_tb_check, pass ? 1 : s_tb_mask);
        u.key[0] = pass ? 2 : semi < 0 ? 0 : 1;
        push(&u);
        dkCmdBufDraw(s_cmd, DkPrimitive_Triangles, n, 1, first, 0);
        note_draw();
    }
    s_gpu_dirty = 1;
}

static void textured_triangle(const int *xs, const int *ys, const int *us, const int *vs, const float *col,
                              uint16_t texpage, uint16_t clut_x, uint16_t clut_y, int rawtex, int semi, const int *lim)
{
    int lim_buf[4], mu[3], mv[3];
    if (!s_ctx_ok) return;
    if (!lim) {
        for (int i = 0; i < 3; ++i) { mu[i] = us[i]; mv[i] = vs[i]; }
        psx_uv_tri_center_sample(xs, ys, mu, mv, s_pq_valid, lim_buf);
        us = mu; vs = mv; lim = lim_buf;
    }
    int base_x = (texpage & 15) * 64, base_y = (texpage >> 4 & 1) * 256, depth = texpage >> 7 & 3;
    if (depth > 2) depth = 2;
    if (s_mask_check && !s_stencil_live) stencil_start();
    flush_geometry();
    flush_cpu_upload();
    pack_if_sampling(base_x, base_y, depth, clut_x, clut_y);
    if (s_tcount && (semi >= 0 || semi != s_tb_semi || s_mask_set != s_tb_mask || s_mask_check != s_tb_check ||
                     s_texfilter != s_tb_filter || memcmp(s_tw, s_tb_twin, sizeof s_tw) ||
                     s_batch_at + (s_tcount + 3) * sizeof(TexVert) > DATA_SLICE))
        flush_tex_batch();
    if (!s_tcount) {
        s_tmap = batch_start(sizeof(TexVert));
        s_tb_semi = semi; s_tb_mask = s_mask_set; s_tb_check = s_mask_check; s_tb_filter = s_texfilter;
        memcpy(s_tb_twin, s_tw, sizeof s_tw);
    }
    int bx0 = xs[0], bx1 = xs[0], by0 = ys[0], by1 = ys[0];
    for (int i = 0; i < 3; ++i) {
        s_tmap[s_tcount++] = (TexVert){ {
            PCX(i, xs[i]), PCY(i, ys[i]), (float)us[i], (float)vs[i],
            col[i * 3], col[i * 3 + 1], col[i * 3 + 2], 1.0f,
            (float)base_x, (float)base_y, (float)clut_x, (float)clut_y, (float)depth, (float)rawtex,
            (float)lim[0], (float)lim[1], (float)lim[2], (float)lim[3], s_pq_valid ? s_pq[i] : 0.0f } };
        if (xs[i] < bx0) bx0 = xs[i];
        if (xs[i] > bx1) bx1 = xs[i];
        if (ys[i] < by0) by0 = ys[i];
        if (ys[i] > by1) by1 = ys[i];
    }
    if (s_pc_valid) { bx1++; by1++; }
    rect_add(&s_pack_dirty, bx0 < s_da_x1 ? s_da_x1 : bx0, by0 < s_da_y1 ? s_da_y1 : by0,
             bx1 > s_da_x2 ? s_da_x2 : bx1, by1 > s_da_y2 ? s_da_y2 : by1);
    s_gpu_dirty = 1;
}

static void dkb_draw_textured_rect_scaled(int x, int y, int w, int h, int u0, int v0, int u1, int v1,
                                          uint16_t cx, uint16_t cy, uint16_t tp)
{
    if (w <= 0 || h <= 0) return;
    float r = (float)s_mod_r / 255.0f, g = (float)s_mod_g / 255.0f, b = (float)s_mod_b / 255.0f;
    float col[9] = { r, g, b, r, g, b, r, g, b };
    int lim[4], semi = s_semi_en ? s_semi_mode : -1;
    psx_uv_rect_limits(u0, v0, u1, v1, lim);
    psx_uv_rect_mirror_offset(&u0, &v0, &u1, &v1);
    int xs[2][3] = { { x, x + w, x }, { x + w, x, x + w } }, ys[2][3] = { { y, y, y + h }, { y, y + h, y + h } };
    int us[2][3] = { { u0, u1, u0 }, { u1, u0, u1 } }, vs[2][3] = { { v0, v0, v1 }, { v0, v1, v1 } };
    for (int i = 0; i < 2; ++i)
        textured_triangle(xs[i], ys[i], us[i], vs[i], col, tp, cx, cy, s_mod_raw, semi, lim);
}
static void dkb_draw_textured_rect(int x, int y, int w, int h, int u, int v, uint16_t cx, uint16_t cy, uint16_t tp)
{
    dkb_draw_textured_rect_scaled(x, y, w, h, u, v, u + w, v + h, cx, cy, tp);
}
static void dkb_draw_textured_triangle(int x0, int y0, int u0, int v0, int x1, int y1, int u1, int v1,
                                       int x2, int y2, int u2, int v2, uint16_t cx, uint16_t cy, uint16_t tp)
{
    int xs[3] = { x0, x1, x2 }, ys[3] = { y0, y1, y2 }, us[3] = { u0, u1, u2 }, vs[3] = { v0, v1, v2 };
    float r = (float)s_mod_r / 255.0f, g = (float)s_mod_g / 255.0f, b = (float)s_mod_b / 255.0f;
    float col[9] = { r, g, b, r, g, b, r, g, b };
    textured_triangle(xs, ys, us, vs, col, tp, cx, cy, s_mod_raw, s_semi_en ? s_semi_mode : -1, NULL);
    s_pc_valid = s_pq_valid = 0;
}
static void dkb_draw_shaded_textured_triangle(int x0, int y0, int u0, int v0, uint32_t c0,
                                              int x1, int y1, int u1, int v1, uint32_t c1,
                                              int x2, int y2, int u2, int v2, uint32_t c2,
                                              uint16_t cx, uint16_t cy, uint16_t tp, int raw)
{
    int xs[3] = { x0, x1, x2 }, ys[3] = { y0, y1, y2 }, us[3] = { u0, u1, u2 }, vs[3] = { v0, v1, v2 };
    float col[9];
    col888(c0, col); col888(c1, col + 3); col888(c2, col + 6);
    textured_triangle(xs, ys, us, vs, col, tp, cx, cy, raw, s_semi_en ? s_semi_mode : -1, NULL);
    s_pc_valid = s_pq_valid = 0;
}

/* ---- VRAM ----------------------------------------------------------------- */
static void dkb_copy_rect(int sx, int sy, int dx, int dy, int w, int h)
{
    if (!s_ctx_ok || w <= 0 || h <= 0) return;
    if (s_mask_check && !s_stencil_live) stencil_start();
    flush_cpu_upload(); flush_tex_batch(); flush_geometry();
    if (sx + w > VRAM_W) w = VRAM_W - sx;
    if (dx + w > VRAM_W) w = VRAM_W - dx;
    if (sy + h > VRAM_H) h = VRAM_H - sy;
    if (dy + h > VRAM_H) h = VRAM_H - dy;
    if (w <= 0 || h <= 0) return;
    int S = s_scale;
    DkImageView from, to;
    DkImageRect r = { (uint32_t)(sx * S), (uint32_t)(sy * S), 0, (uint32_t)(w * S), (uint32_t)(h * S), 1 };
    view_of(&from, IMG_HR);
    view_of(&to, IMG_SCRATCH);
    copy_barrier();
    dkCmdBufCopyImage(s_cmd, &from, &r, &to, &r, 0);
    copy_barrier();
    blit_draws(dx, dy, w, h, IMG_SCRATCH, 1, (sx - dx) * S, (sy - dy) * S, 0, 0);
    rect_add(&s_pack_dirty, dx, dy, dx + w - 1, dy + h - 1);
    s_gpu_dirty = 1;
    s_stat.copies++;
    if (s_vram)
        for (int i = 0; i < h; ++i) {
            int row = dy > sy ? h - 1 - i : i;      /* overlap: from the far end */
            memmove(s_vram + (size_t)(dy + row) * VRAM_W + dx, s_vram + (size_t)(sy + row) * VRAM_W + sx, (size_t)w * 2);
        }
}

static void dkb_fill_rect(int x, int y, int w, int h, uint16_t color)
{
    sw_fill_rect(x, y, w, h, color);
    if (!s_ctx_ok) return;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > VRAM_W) w = VRAM_W - x;
    if (y + h > VRAM_H) h = VRAM_H - y;
    if (w <= 0 || h <= 0) return;
    /* A large fill (the frame clear) goes to the GPU as a rectangle: uploading
     * it would push a whole screen through the CPU every frame. */
    if (w * h >= 4096) {
        int sen = s_semi_en, ms = s_mask_set, mc = s_mask_check;
        int a = s_da_x1, b = s_da_y1, c = s_da_x2, d = s_da_y2;
        flush_cpu_upload(); flush_tex_batch(); flush_geometry();
        s_semi_en = 0; s_mask_set = color >> 15; s_mask_check = 0;
        s_da_x1 = x; s_da_y1 = y; s_da_x2 = x + w - 1; s_da_y2 = y + h - 1;
        dkb_draw_flat_rect(x, y, w, h, color);
        flush_geometry();
        s_semi_en = sen; s_mask_set = ms; s_mask_check = mc;
        s_da_x1 = a; s_da_y1 = b; s_da_x2 = c; s_da_y2 = d;
        return;
    }
    up_add(x, y, x + w - 1, y + h - 1);
}

/* 24-bit video frames are shown from the CPU's VRAM; as 1555 they are noise,
 * so frame-sized transfers stay off the GPU while one is on screen. */
static int s_depth24;
static int depth24_is_frame(int x, int y, int w, int h)
{
    GpuDisplayInfo di;
    if (!gpu_display_is_depth24() || w <= 0 || h <= 0) return 0;
    gpu_get_display_info(&di);
    int fw = (int)((di.width * 3u + 1u) / 2u), fh = (int)di.height;
    if (fw < 8) fw = 8;
    if (fh < 1) fh = 1;
    if (w <= 256 && h <= 256) return 0;
    int dx = (int)(di.display_x & 1023u), dy = (int)(di.display_y & 511u);
    x &= VRAM_W - 1; y &= VRAM_H - 1;
    if (x + w <= dx || x >= dx + fw || y + h <= dy || y >= dy + fh) return 0;
    return (h >= fh - 8 && h <= fh + 16 && w >= fw * 3 / 4) || (int64_t)w * h >= (int64_t)fw * fh / 2;
}
static void depth24_policy(void)
{
    int d = gpu_display_is_depth24();
    if (d != s_depth24) {
        s_up_nrects = 0;
        if (!d) gpu_depth24_upload_span_reset();
    }
    s_depth24 = d;
}

static void dkb_vram_transfer_in(int x, int y, int w, int h, const uint16_t *data)
{
    sw_vram_transfer_in(x, y, w, h, data);
    if (!s_ctx_ok) return;
    depth24_policy();
    if (s_depth24 && depth24_is_frame(x, y, w, h) && !(w >= VRAM_W && h >= VRAM_H)) return;
    up_add_transfer(x, y, w, h);
}
static void dkb_vram_transfer_out(int x, int y, int w, int h, uint16_t *data)
{
    ensure_cpu();
    for (int row = 0; row < h; ++row)
        for (int col = 0; col < w; ++col)
            data[row * w + col] = s_vram ? s_vram[((y + row) & (VRAM_H - 1)) * VRAM_W + ((x + col) & (VRAM_W - 1))] : 0;
}
static void dkb_vram_write(int x, int y, uint16_t pixel)
{
    sw_vram_write(x, y, pixel);
    if (!s_ctx_ok) return;
    depth24_policy();
    x &= VRAM_W - 1; y &= VRAM_H - 1;
    up_add(x, y, x, y);
}
static uint16_t dkb_vram_read(int x, int y)
{
    ensure_cpu();
    return s_vram ? s_vram[(y & (VRAM_H - 1)) * VRAM_W + (x & (VRAM_W - 1))] : 0;
}
static int dkb_render_display(uint32_t *o, int p, int dx, int dy, int dw, int dh)
{
    ensure_cpu();
    return sw_render_display(o, p, dx, dy, dw, dh);
}

/* ---- state setters --------------------------------------------------------- */
static void dkb_init(uint16_t *vram) { s_vram = vram; sw_renderer_init(vram); }
static void dkb_set_scale(int scale) { if (!s_ctx_ok && scale >= 1) s_scale = s_alloc = scale > DK_MAX_SCALE ? DK_MAX_SCALE : scale; }
static int  dkb_scale(void) { return s_scale; }
static void dkb_set_texture_filter(int b) { s_texfilter = b ? 1 : 0; }
static int  dkb_texture_filter(void) { return s_texfilter; }
static void dkb_set_draw_area(int x1, int y1, int x2, int y2)
{
    if (x1 != s_da_x1 || y1 != s_da_y1 || x2 != s_da_x2 || y2 != s_da_y2) { flush_tex_batch(); flush_geometry(); }
    s_da_x1 = x1; s_da_y1 = y1; s_da_x2 = x2; s_da_y2 = y2;
}
static void dkb_get_draw_area(int *x1, int *y1, int *x2, int *y2)
{
    if (x1) *x1 = s_da_x1;
    if (y1) *y1 = s_da_y1;
    if (x2) *x2 = s_da_x2;
    if (y2) *y2 = s_da_y2;
}
static void dkb_set_draw_offset(int x, int y) { (void)x; (void)y; }     /* gpu.c adds it */
static void dkb_set_semi_transparency(int e, int m) { s_semi_en = e ? 1 : 0; s_semi_mode = m & 3; }
static void dkb_set_mask_bits(int s, int c) { s_mask_set = s ? 1 : 0; s_mask_check = c ? 1 : 0; }
static void dkb_set_texture_window(uint32_t raw)
{
    for (int i = 0; i < 4; ++i) s_tw[i] = (int)(raw >> (5 * i) & 31);
}
static void dkb_set_color_modulation(int r, int g, int b, int raw)
{
    s_mod_r = r; s_mod_g = g; s_mod_b = b; s_mod_raw = raw ? 1 : 0;
}
static void dkb_set_precise_triangle(int on, int32_t x0, int32_t y0, int32_t x1, int32_t y1, int32_t x2, int32_t y2)
{
    const int32_t x[3] = { x0, x1, x2 }, y[3] = { y0, y1, y2 };
    s_pc_valid = on ? 1 : 0;
    for (int i = 0; on && i < 3; ++i) { s_pc_x[i] = (float)x[i] / 65536.0f; s_pc_y[i] = (float)y[i] / 65536.0f; }
}
static void dkb_set_perspective_triangle(int on, float q0, float q1, float q2)
{
    s_pq_valid = on && q0 > 0.0f && q1 > 0.0f && q2 > 0.0f;
    s_pq[0] = q0; s_pq[1] = q1; s_pq[2] = q2;
    sw_set_perspective_triangle(on, q0, q1, q2);
}

/* ---- the screen ------------------------------------------------------------ */
static void present_state(int prog, int img, int linear)
{
    DkDepthStencilState ds;
    dkDepthStencilStateDefaults(&ds);
    ds.depthTestEnable = ds.depthWriteEnable = 0;
    bind_program(prog);
    bind_vertices(0);
    bind_texture(img, linear);
    bind_blend(0);
    bind_colour_write(1);
    dkCmdBufBindDepthStencilState(s_cmd, &ds);
    s_b.stencil = -1;
}

static void present_target(const DkImage *image, int clear)
{
    DkImageView v;
    const DkImageView *pv = &v;
    dkImageViewDefaults(&v, image);
    dkCmdBufBindRenderTargets(s_cmd, &pv, 1, NULL);
    s_b.target = TARGET_SCREEN;
    s_b.sw = -1;
    if (clear) {
        const float black[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
        scissor(0, 0, SCREEN_W, SCREEN_H);
        bind_colour_write(1);
        dkCmdBufClearColor(s_cmd, 0, DkColorMask_RGBA, black);
    }
}

/* Source texels sx..sx+sw of an iw x ih image into x..x+w of the target. */
static void present_quad(int prog, int img, int linear, float iw, float ih, float sx, float sy, float sw, float sh,
                         int x, int y, int w, int h)
{
    Uniforms u = { .uv = { sx / iw, sy / ih, (sx + sw) / iw, (sy + sh) / ih },
                   .clampr = { (sx + 0.5f) / iw, (sy + 0.5f) / ih, (sx + sw - 0.5f) / iw, (sy + sh - 0.5f) / ih } };
    DkViewport vp = { (float)x, (float)y, (float)w, (float)h, 0.0f, 1.0f };
    if (w <= 0 || h <= 0) return;
    present_state(prog, img, linear);
    dkCmdBufSetViewports(s_cmd, 0, &vp, 1);
    scissor(x < 0 ? 0 : x, y < 0 ? 0 : y, w, h);
    push(&u);
    dkCmdBufDraw(s_cmd, DkPrimitive_Triangles, 3, 1, 0, 0);
    s_stat.draws++;             /* no list break: the target would be lost */
}

static void osd_draw(const uint32_t *px, int w, int h, int x, int y)
{
    if (!px || w <= 0 || h <= 0 || w > SCREEN_W || h > SCREEN_H) return;
    uint32_t size = (uint32_t)(w * h) * 4;
    s_data_used = align_up(s_data_used, 256);
    if (s_data_used + size > DATA_SLICE) return;
    uint32_t at = s_data_used;
    s_data_used += size;
    memcpy(data_cpu(at), px, size);
    copy_barrier();
    copy_up(at, IMG_OSD, 0, 0, w, h);
    copy_barrier();
    present_quad(PROG_PRESENT, IMG_OSD, 0, SCREEN_W, SCREEN_H, 0, 0, (float)w, (float)h, x, y, w, h);
}

static void letterbox(int num, int den, int *x, int *y, int *w, int *h)
{
    if (s_title_view == 1 && num * 3 == den * 4) { *x = *y = 0; *w = SCREEN_W; *h = SCREEN_H; return; }
    int dw = SCREEN_W, dh = SCREEN_W * den / num;
    if (dh > SCREEN_H) { dh = SCREEN_H; dw = SCREEN_H * num / den; }
    *x = (SCREEN_W - dw) / 2; *y = (SCREEN_H - dh) / 2; *w = dw; *h = dh;
}

static void stat_log(void)
{
    u64 now = armGetSystemTick();
    if (!s_stat.since) s_stat.since = now;
    s_stat.frames++;
    u64 ns = armTicksToNs(now - s_stat.since);
    if (ns < 10000000000ull) return;
    double f = (double)s_stat.frames;
    fprintf(stderr, "[deko3d] %.1f fps; a frame: %.0f draws, %.1f lists, %.1f packs, %.1f uploads, %.1f copies, "
            "%.2f reads, %.2f syncs, %.2f ms waiting\n", f * 1e9 / (double)ns, s_stat.draws / f, s_stat.lists / f,
            s_stat.packs / f, s_stat.uploads / f, s_stat.copies / f, s_stat.reads / f, s_stat.syncs / f,
            (double)armTicksToNs(s_stat.wait) / 1e6 / f);
    memset(&s_stat, 0, sizeof s_stat);
    s_stat.since = now;
}

static int docked(void)
{
#ifdef BBS_DEKO3D_SHIM
    return getenv("DKSHIM_DOCKED") != NULL;
#else
    return appletGetOperationMode() == AppletOperationMode_Console;
#endif
}

/* Draw at another internal size: what is on the GPU comes back to the CPU's
 * VRAM and goes up again at the new one. Between frames only. */
static void rescale(int scale)
{
    flush_cpu_upload(); flush_tex_batch(); flush_geometry();
    ensure_cpu();
    s_scale = scale;
    s_b.target = TARGET_NONE;            /* the viewport follows the scale */
    s_b.sw = -1;
    s_up_nrects = 0;
    up_add_transfer(0, 0, VRAM_W, VRAM_H);
    flush_cpu_upload();
    s_last.img = -1;
    fprintf(stderr, "[deko3d] internal scale %dx\n", scale);
}

/* The scale for the next frame: the setting of this mode (handheld or docked),
 * less while dynamic resolution finds the GPU too slow for it. */
static void scale_update(void)
{
    int want = bbs_ui_scale(docked());
    if (want > s_alloc) want = s_alloc;
    if (want < 1) want = 1;
    if (!bbs_ui_dynamic() || !s_dyn.level || s_dyn.level > want) s_dyn.level = want;
    if (s_dyn.level != s_scale) rescale(s_dyn.level);
}

/* Once a second: slow and waiting for the GPU means one step down; a while at
 * full speed means one step back up, waiting longer each time that fails. */
static void frame_rate(void)
{
    u64 now = armGetSystemTick();
    if (!s_dyn.since) { s_dyn.since = now; s_dyn.wait_base = s_stat.wait; }
    s_dyn.frames++;
    u64 ns = armTicksToNs(now - s_dyn.since);
    if (ns < 1000000000ull) return;
    s_dyn.fps = s_dyn.frames * 1e9 / (double)ns;
    u64 wait = s_stat.wait >= s_dyn.wait_base ? s_stat.wait - s_dyn.wait_base : s_stat.wait;
    double wait_ms = (double)armTicksToNs(wait) / 1e6 / s_dyn.frames;
    if (bbs_ui_dynamic() && ns < 3000000000ull) {      /* not across a pause */
        if (s_dyn.fps < 56.0 && wait_ms > 5.0 && s_dyn.level > 1) {
            s_dyn.level--;
            if (s_dyn.good < 3 && s_dyn.hold < 120) s_dyn.hold *= 2;
            s_dyn.good = 0;
        } else if (s_dyn.fps >= 58.0 && ++s_dyn.good >= s_dyn.hold) {
            s_dyn.level++;               /* scale_update caps it */
            s_dyn.good = 0;
        }
    }
    s_dyn.since = now;
    s_dyn.frames = 0;
    s_dyn.wait_base = s_stat.wait;
}

/* img < 0: black. The rest is the picture's place in img. */
static void present(int img, int iw, int ih, int sx, int sy, int sw, int sh, int linear, int native_h, int force_4_3)
{
    int x, y, w, h;
    if (!s_layer) {
        s_last.img = img; s_last.iw = iw; s_last.ih = ih; s_last.sx = sx; s_last.sy = sy;
        s_last.sw = sw; s_last.sh = sh; s_last.linear = linear; s_last.native_h = native_h;
        s_last.force_4_3 = force_4_3;
    }
    if (img == IMG_HR) read_barrier();
    letterbox(force_4_3 ? 4 : s_aspect_num, force_4_3 ? 3 : s_aspect_den, &x, &y, &w, &h);
    int ambient = img >= 0 && s_title_view == 2 && x > 0;
    if (ambient)
        for (int i = 0; i < 3; ++i) {
            present_target(&s_img[IMG_AMB0 + i], 0);
            if (!i) present_quad(PROG_PRESENT, img, 1, (float)iw, (float)ih, (float)sx, (float)sy, (float)sw,
                                 (float)sh, 0, 0, k_amb[0][0], k_amb[0][1]);
            else present_quad(PROG_PRESENT, IMG_AMB0 + i - 1, 1, k_amb[i - 1][0], k_amb[i - 1][1], 0, 0,
                              k_amb[i - 1][0], k_amb[i - 1][1], 0, 0, k_amb[i][0], k_amb[i][1]);
            read_barrier();
        }
    /* The game's work goes to the GPU before the wait for a free screen. */
    list_submit();
    list_begin();
    dkQueueFlush(s_queue);
    u64 t = armGetSystemTick();
    int slot = dkQueueAcquireImage(s_queue, s_swapchain);
    s_stat.wait += armGetSystemTick() - t;
    if (slot < 0) { frame_end(); return; }
    present_target(&s_screen[slot], 1);
    if (ambient)
        present_quad(PROG_AMBIENT, IMG_AMB2, 1, k_amb[2][0], k_amb[2][1], 0, 0, k_amb[2][0], k_amb[2][1],
                     0, 0, SCREEN_W, SCREEN_H);
    if (native_h > 0 && native_h < 240) {      /* a short band keeps its place in the frame */
        int ch = h * native_h / 240;
        y += (h - ch) / 2;
        h = ch;
    }
    if (img >= 0)
        present_quad(PROG_PRESENT, img, linear, (float)iw, (float)ih, (float)sx, (float)sy, (float)sw, (float)sh,
                     x, y, w, h);
    const uint32_t *px = NULL;
    int ow = 0, oh = 0;
    if (host_osd_image(&px, &ow, &oh)) osd_draw(px, ow, oh, 16, 16);
    px = NULL;
    if (host_osd_volume_image(&px, &ow, &oh)) osd_draw(px, ow, oh, SCREEN_W - ow - 16, (SCREEN_H - oh) / 2);
    host_osd_present_done();
    if (s_layer) {
        osd_draw(s_layer, s_layer_w, s_layer_h, s_layer_x, s_layer_y);
    } else if (bbs_ui_fps(s_dyn.fps, s_scale, &px, &ow, &oh)) {
        osd_draw(px, ow, oh, SCREEN_W - ow - 16, 16);
    }
    list_submit();
    dkQueuePresentImage(s_queue, s_swapchain, slot);
    frame_end();
    stat_log();
    if (s_failed || dkQueueIsInErrorState(s_queue)) {
        dk_log("the GPU reported an error; the next start uses OpenGL");
        bbs_dk_failed();
        abort();
    }
    bbs_dk_presented();
    if (!s_layer) { frame_rate(); scale_update(); }
}

void bbs_dk_show(const uint32_t *px, int w, int h, int x, int y, int over_game)
{
    if (!s_ctx_ok) return;
    flush_cpu_upload(); flush_tex_batch(); flush_geometry();
    s_layer = px; s_layer_w = w; s_layer_h = h; s_layer_x = x; s_layer_y = y;
    if (over_game)
        present(s_last.img, s_last.iw, s_last.ih, s_last.sx, s_last.sy, s_last.sw, s_last.sh, s_last.linear,
                s_last.native_h, s_last.force_4_3);
    else
        present(-1, 1, 1, 0, 0, 1, 1, 0, 0, 0);
    s_layer = NULL;
    s_dyn.since = 0;
}

int vk_renderer_present_vram(int disp_x, int disp_y, int w, int h, int linear, int force_4_3)
{
    (void)linear;                  /* the scale is never the screen's: always filtered */
    if (!s_ctx_ok) return 0;
    flush_cpu_upload(); flush_tex_batch(); flush_geometry();
    int S = s_scale;
    present(IMG_HR, VRAM_W * s_alloc, VRAM_H * s_alloc, disp_x * S, disp_y * S, w * S, h * S, 1, 0, force_4_3);
    return 1;
}

void vk_renderer_present_blank(void)
{
    if (!s_ctx_ok) return;
    flush_tex_batch(); flush_geometry();
    present(-1, 1, 1, 0, 0, 1, 1, 0, 0, 0);
}

void vk_renderer_present_cpu(const uint32_t *pixels, int src_w, int src_h, int linear, int force_4_3)
{
    (void)linear;
    if (!s_ctx_ok || !pixels || src_w <= 0 || src_h <= 0 || src_w > CPU_IMG_W || src_h > CPU_IMG_H) {
        vk_renderer_present_blank();
        return;
    }
    flush_tex_batch(); flush_geometry();
    uint32_t at = data_take((uint32_t)(src_w * src_h) * 4);
    memcpy(data_cpu(at), pixels, (size_t)src_w * src_h * 4);
    copy_barrier();
    copy_up(at, IMG_CPU, 0, 0, src_w, src_h);
    copy_barrier();
    present(IMG_CPU, CPU_IMG_W, CPU_IMG_H, 0, 0, src_w, src_h, 1, src_h, force_4_3);
}

int  vk_renderer_present_wide(int x, int y, int h, int linear) { (void)x; (void)y; (void)h; (void)linear; return 0; }
void vk_renderer_sync_cpu(void) { ensure_cpu(); }
void vk_renderer_set_present_mode(int mode) { (void)mode; }     /* always the screen's refresh */
void vk_renderer_set_display_aspect(int num, int den)
{
    if (num <= 0 || den <= 0) { num = 4; den = 3; }
    s_aspect_num = num; s_aspect_den = den;
}
void dk_renderer_set_title_view(int mode) { s_title_view = mode < 0 || mode > 2 ? 0 : mode; }
int  vk_perf_json(char *out, int cap, int count) { (void)count; return snprintf(out, (size_t)cap, "[]"); }

void vk_renderer_restage_vram_after_savestate(void)
{
    if (!s_ctx_ok || !s_vram) return;
    s_up_nrects = 0;
    up_add_transfer(0, 0, VRAM_W, VRAM_H);
    flush_cpu_upload();
    s_depth24 = gpu_display_is_depth24();
}

/* ---- start and end --------------------------------------------------------- */
int vk_renderer_init_context(struct SDL_Window *win)
{
    (void)win;                     /* the console has one window: nwindowGetDefault() */
    if (s_ctx_ok) return 1;
    DkDeviceMaker dm;
    DkQueueMaker qm;
    DkCmdBufMaker cm;
    dkDeviceMakerDefaults(&dm);
    dm.cbDebug = dk_debug;
    s_dev = dkDeviceCreate(&dm);
    if (!s_dev) { dk_log("no device"); return 0; }
    dkQueueMakerDefaults(&qm, s_dev);
    qm.flags = DkQueueFlags_Graphics;
    qm.commandMemorySize = 1u << 20;
    qm.flushThreshold = 128u << 10;
    s_queue = dkQueueCreate(&qm);
    const uint32_t F = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
    s_cmd_mem  = mem_make(CMD_SLICE * FRAMES, F);
    s_data_mem = mem_make(DATA_SLICE * FRAMES, F);
    s_misc_mem = mem_make(0x1000, F);          /* uniforms, 0x400 image and 0x800 sampler descriptors */
    s_read_mem = mem_make(VRAM_W * VRAM_H * 2, DkMemBlockFlags_CpuCached | DkMemBlockFlags_GpuCached);
    dkCmdBufMakerDefaults(&cm, s_dev);
    cm.cbAddMem = cmd_more;
    s_cmd = dkCmdBufCreate(&cm);
    if (!s_queue || !s_cmd_mem || !s_data_mem || !s_misc_mem || !s_read_mem || !s_cmd) {
        dk_log("out of memory");
        vk_renderer_shutdown();
        return 0;
    }
    s_data_cpu = dkMemBlockGetCpuAddr(s_data_mem);
    s_data_gpu = dkMemBlockGetGpuAddr(s_data_mem);
    s_ubo = dkMemBlockGetGpuAddr(s_misc_mem);
    dkMemBlockFlushCpuCache(s_read_mem, 0, VRAM_W * VRAM_H * 2);
    DkSamplerDescriptor *sd = (DkSamplerDescriptor *)((uint8_t *)dkMemBlockGetCpuAddr(s_misc_mem) + 0x800);
    for (int i = 0; i < 2; ++i) {
        DkSampler s;
        dkSamplerDefaults(&s);
        s.minFilter = s.magFilter = i ? DkFilter_Linear : DkFilter_Nearest;
        for (int k = 0; k < 3; ++k) s.wrapMode[k] = DkWrapMode_ClampToEdge;
        dkSamplerDescriptorInitialize(&sd[i], &s);
    }
    if (!create_shaders() || !create_images() || s_failed) {
        dk_log("start failed");
        vk_renderer_shutdown();
        return 0;
    }
    s_frame = 0;
    slices_restart();
    dkCmdBufBarrier(s_cmd, DkBarrier_Full, DkInvalidateFlags_Descriptors);
    /* The stencil and every image start from known contents. */
    DkImageView v, d;
    const DkImageView *pv = &v;
    const float zero[4] = { 0 };
    view_of(&v, IMG_HR);
    view_of(&d, IMG_DS);
    dkCmdBufBindRenderTargets(s_cmd, &pv, 1, &d);
    scissor(0, 0, VRAM_W * s_scale, VRAM_H * s_scale);
    bind_colour_write(1);
    dkCmdBufClearColor(s_cmd, 0, DkColorMask_RGBA, zero);
    dkCmdBufClearDepthStencil(s_cmd, true, 0.0f, 0xFF, 0);
    gpu_sync();
    s_ctx_ok = 1;
    if (s_vram) { s_up_nrects = 0; up_add_transfer(0, 0, VRAM_W, VRAM_H); }
    dk_log("ready");
#ifdef BBS_DEKO3D_SHIM
    if (getenv("DKSHIM_STENCIL")) stencil_start();      /* test: as if the mask check were used */
#endif
    return 1;
}

void vk_renderer_shutdown(void)
{
    if (!s_dev) return;
    s_ctx_ok = 0;
    /* The swapchain before its images, every block before the device: hbloader
     * takes this process over, and a block left mapped crashes it. */
    if (s_queue) dkQueueWaitIdle(s_queue);
    if (s_swapchain) dkSwapchainDestroy(s_swapchain);
    if (s_cmd) dkCmdBufDestroy(s_cmd);
    if (s_queue) dkQueueDestroy(s_queue);
    DkMemBlock *m[] = { &s_screen_mem, &s_image_mem, &s_code_mem, &s_cmd_mem, &s_data_mem, &s_misc_mem, &s_read_mem };
    for (size_t i = 0; i < sizeof m / sizeof m[0]; ++i)
        if (*m[i]) { dkMemBlockDestroy(*m[i]); *m[i] = NULL; }
    dkDeviceDestroy(s_dev);
    s_swapchain = NULL; s_cmd = NULL; s_queue = NULL; s_dev = NULL;
}

static const GpuRenderBackend DK_BACKEND = {
    .name = "deko3d",
    .init = dkb_init,
    .set_scale = dkb_set_scale,
    .scale = dkb_scale,
    .set_texture_filter = dkb_set_texture_filter,
    .texture_filter = dkb_texture_filter,
    .set_semi_transparency = dkb_set_semi_transparency,
    .set_mask_bits = dkb_set_mask_bits,
    .set_texture_window = dkb_set_texture_window,
    .set_color_modulation = dkb_set_color_modulation,
    .set_precise_triangle = dkb_set_precise_triangle,
    .set_perspective_triangle = dkb_set_perspective_triangle,
    .fill_rect = dkb_fill_rect,
    .copy_rect = dkb_copy_rect,
    .draw_flat_triangle = dkb_draw_flat_triangle,
    .draw_gouraud_triangle = dkb_draw_gouraud_triangle,
    .draw_textured_triangle = dkb_draw_textured_triangle,
    .draw_shaded_textured_triangle = dkb_draw_shaded_textured_triangle,
    .draw_flat_rect = dkb_draw_flat_rect,
    .draw_textured_rect = dkb_draw_textured_rect,
    .draw_textured_rect_scaled = dkb_draw_textured_rect_scaled,
    .draw_line = dkb_draw_line,
    .draw_shaded_line = dkb_draw_shaded_line,
    .render_display = dkb_render_display,
    .render_display_hires = dkb_render_display,
    .vram_write = dkb_vram_write,
    .vram_read = dkb_vram_read,
    .vram_transfer_in = dkb_vram_transfer_in,
    .vram_transfer_out = dkb_vram_transfer_out,
    .set_draw_area = dkb_set_draw_area,
    .get_draw_area = dkb_get_draw_area,
    .set_draw_offset = dkb_set_draw_offset,
};
const GpuRenderBackend *vk_backend_get(void) { return &DK_BACKEND; }
