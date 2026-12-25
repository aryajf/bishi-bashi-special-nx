/* Test only, never in the .nro: the part of deko3d that gpu_dk_renderer.c
 * calls, done with desktop OpenGL 4.5, so that the Switch renderer and its
 * shaders can run on a PC with the real game. Commands run as they are
 * recorded. It also checks what the real GPU would not forgive:
 *   - sampling or copying an image that was written since the last barrier;
 *   - drawing with something not bound since the list began;
 *   - too many draws in a list, memory reused before its fence. */
#define GL_GLEXT_PROTOTYPES
#include <GL/gl.h>
#include <GL/glext.h>
#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/syscall.h>
#include <linux/perf_event.h>
#include "switch.h"
#include "deko3d.h"
#include "bbs_dk.h"

static SDL_Window *s_win;
/* DKSHIM_NULL=1: record everything, draw nothing. What is left on the main
 * thread is the emulation and the renderer's own work, as on the Switch. */
static int s_null;
static int s_errors, s_list_draws;
static void bad(const char *what)
{
    if (s_errors++ < 40) fprintf(stderr, "[dk-shim] RULE BROKEN: %s\n", what);
}

/* ---- opaque types: ours kept inside deko3d.h's storage ---- */
typedef struct { DkImageFormat fmt; uint32_t w, h, flags; } Layout;
typedef struct { GLuint tex, fbo; Layout l; int drawn, copied; } Img;
typedef struct { GLuint prog; int frag; } Sh;
_Static_assert(sizeof(Layout) <= sizeof(DkImageLayout), "layout");
_Static_assert(sizeof(Sh) <= sizeof(DkShader), "shader");
_Static_assert(sizeof(Img *) <= sizeof(DkImage), "image");
#define IMG(i) (*(Img **)(void *)(i))
static Img *s_all[64]; static int s_nall;

struct tag_DkMemBlock { uint8_t *p; uint32_t size; };
struct tag_DkSwapchain { const DkImage *img[8]; int n, next; };
static int s_dummy;

static void APIENTRY gl_msg(GLenum src, GLenum type, GLuint id, GLenum sev, GLsizei n, const GLchar *m, const void *u)
{
    (void)src; (void)id; (void)n; (void)u; (void)sev;
    if (type == GL_DEBUG_TYPE_ERROR && s_errors++ < 40) fprintf(stderr, "[dk-shim] GL: %s\n", m);
}

DkDevice dkDeviceCreate(DkDeviceMaker const *m)
{
    (void)m;
    s_null = getenv("DKSHIM_NULL") != NULL;
    for (Uint32 i = 1; i < 32 && !s_win; ++i) s_win = SDL_GetWindowFromID(i);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 4);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 5);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_DEBUG_FLAG);
    if (!SDL_GL_CreateContext(s_win)) { fprintf(stderr, "[dk-shim] %s\n", SDL_GetError()); return NULL; }
    SDL_GL_SetSwapInterval(0);
    glEnable(GL_DEBUG_OUTPUT); glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS);
    glDebugMessageCallback(gl_msg, NULL);
    glClipControl(GL_UPPER_LEFT, GL_ZERO_TO_ONE);     /* deko3d's default: row 0 is the top */
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1); glPixelStorei(GL_PACK_ALIGNMENT, 1);
    GLuint vao; glCreateVertexArrays(1, &vao); glBindVertexArray(vao);
    fprintf(stderr, "[dk-shim] deko3d stand-in on %s\n", (const char *)glGetString(GL_RENDERER));
    return (DkDevice)&s_dummy;
}
void dkDeviceDestroy(DkDevice d) { (void)d; fprintf(stderr, "[dk-shim] end: %d rule breaks\n", s_errors); }

DkMemBlock dkMemBlockCreate(DkMemBlockMaker const *m)
{
    struct tag_DkMemBlock *b = calloc(1, sizeof *b);
    b->size = m->size;
    if (m->flags & DkMemBlockFlags_Image) return b;     /* textures live in GL */
    if (posix_memalign((void **)&b->p, 4096, m->size)) return NULL;
    memset(b->p, 0, m->size);
    return b;
}
void dkMemBlockDestroy(DkMemBlock b) { free(b->p); free(b); }
void *dkMemBlockGetCpuAddr(DkMemBlock b) { return b->p; }
DkGpuAddr dkMemBlockGetGpuAddr(DkMemBlock b) { return (DkGpuAddr)(uintptr_t)b->p; }
DkResult dkMemBlockFlushCpuCache(DkMemBlock b, uint32_t o, uint32_t s) { (void)b; (void)o; (void)s; return DkResult_Success; }

/* ---- command memory: counted, so an overflow would show ---- */
struct tag_DkCmdBuf { DkCmdBufAddMemFunc add; void *user; uint32_t used, room; };
DkCmdBuf dkCmdBufCreate(DkCmdBufMaker const *m)
{ struct tag_DkCmdBuf *c = calloc(1, sizeof *c); c->add = m->cbAddMem; c->user = m->userData; return c; }
void dkCmdBufDestroy(DkCmdBuf c) { free(c); }
void dkCmdBufAddMemory(DkCmdBuf c, DkMemBlock b, uint32_t o, uint32_t s)
{ if (o + s > b->size || (o & 3)) bad("command memory out of range"); c->used = 0; c->room = s; }
static void words(DkCmdBuf c, uint32_t n)
{ if (c->used + n * 4 > c->room) c->add(c->user, c, n * 4); c->used += n * 4; }
void dkCmdBufClear(DkCmdBuf c) { c->used = c->room = 0; }

/* ---- state ---- */
static struct {
    Img *rt, *ds; Sh *vs, *fs; int ubo_v, ubo_f, tex, raster, blend_on, blend_state, color, cw, depth, vp, sc, attr, vbuf, stencil_on, stencil_ref;
    DkGpuAddr ubo, imgs, smps, vb; uint32_t stride; DkResHandle h;
} B;
static void forget(void) { memset(&B, 0, sizeof B); s_list_draws = 0; }

DkCmdList dkCmdBufFinishList(DkCmdBuf c) { (void)c; return 1; }
void dkQueueSubmitCommands(DkQueue q, DkCmdList l) { (void)q; (void)l; if (s_list_draws > 48) bad("too many draws in a list"); forget(); }
DkQueue dkQueueCreate(DkQueueMaker const *m) { (void)m; return (DkQueue)&s_dummy; }
void dkQueueDestroy(DkQueue q) { (void)q; }
bool dkQueueIsInErrorState(DkQueue q) { (void)q; return false; }
void dkQueueFlush(DkQueue q) { (void)q; }
void dkQueueWaitIdle(DkQueue q) { (void)q; glFinish(); }
void dkQueueSignalFence(DkQueue q, DkFence *f, bool flush) { (void)q; (void)f; (void)flush; }
DkResult dkFenceWait(DkFence *f, int64_t t) { const char *d = getenv("DKSHIM_GPU_MS"); if (d) SDL_Delay((uint32_t)atoi(d)); /* test: a slow GPU */ (void)f; (void)t; return DkResult_Success; }

/* ---- images ---- */
void dkImageLayoutInitialize(DkImageLayout *o, DkImageLayoutMaker const *m)
{ Layout l = { m->format, m->dimensions[0], m->dimensions[1], m->flags }; memcpy(o, &l, sizeof l); }
uint64_t dkImageLayoutGetSize(DkImageLayout const *o) { const Layout *l = (const void *)o; return (uint64_t)l->w * l->h * (l->fmt == DkImageFormat_R16_Uint ? 2 : 4); }
uint32_t dkImageLayoutGetAlignment(DkImageLayout const *o) { (void)o; return 0x20000; }
void dkImageInitialize(DkImage *o, DkImageLayout const *lo, DkMemBlock b, uint32_t off)
{
    Img *i = calloc(1, sizeof *i);
    i->l = *(const Layout *)(const void *)lo;
    if (off + dkImageLayoutGetSize(lo) > b->size) bad("image past its memory");
    GLenum f = i->l.fmt == DkImageFormat_R16_Uint ? GL_R16UI : i->l.fmt == DkImageFormat_Z24S8 ? GL_DEPTH24_STENCIL8 : GL_RGBA8;
    glCreateTextures(GL_TEXTURE_2D, 1, &i->tex);
    glTextureStorage2D(i->tex, 1, f, (GLsizei)i->l.w, (GLsizei)i->l.h);
    /* Real memory starts as noise: make reads of what was never written show. */
    if (f == GL_RGBA8) { const uint8_t pink[4] = { 255, 0, 255, 255 }; glClearTexImage(i->tex, 0, GL_RGBA, GL_UNSIGNED_BYTE, pink); }
    IMG(o) = i; s_all[s_nall++] = i;
}
void dkImageDescriptorInitialize(DkImageDescriptor *o, DkImageView const *v, bool a, bool b)
{ (void)a; (void)b; Img *i = IMG(v->pImage); memcpy(o, &i, sizeof i); }
void dkSamplerDescriptorInitialize(DkSamplerDescriptor *o, DkSampler const *s)
{
    GLuint n; glCreateSamplers(1, &n);
    GLint f = s->magFilter == DkFilter_Linear ? GL_LINEAR : GL_NEAREST;
    glSamplerParameteri(n, GL_TEXTURE_MIN_FILTER, f); glSamplerParameteri(n, GL_TEXTURE_MAG_FILTER, f);
    glSamplerParameteri(n, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); glSamplerParameteri(n, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    memcpy(o, &n, sizeof n);
}
void dkCmdBufBarrier(DkCmdBuf c, DkBarrier mode, uint32_t inv)
{
    words(c, 8);
    if (mode < DkBarrier_Fragments || !(inv & DkInvalidateFlags_Image)) return;
    for (int i = 0; i < s_nall; ++i) {
        s_all[i]->drawn = 0;
        if (mode == DkBarrier_Full && (inv & DkInvalidateFlags_L2Cache)) s_all[i]->copied = 0;
    }
}

/* ---- shaders: the .dksh files of this build hold the GLSL text ---- */
void dkShaderInitialize(DkShader *o, DkShaderMaker const *m)
{
    char *src = strdup((const char *)m->codeMem->p + m->codeOffset), *v = strstr(src, "#version 460");
    if (v) memcpy(v, "#version 450", 12);
    Sh s = { 0, strstr(src, "gl_Position") == NULL };
    if (m->codeOffset & 0xFF) bad("shader alignment");
    s.prog = glCreateShaderProgramv(s.frag ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER, 1, (const char *const *)&src);
    GLint ok; glGetProgramiv(s.prog, GL_LINK_STATUS, &ok);
    if (!ok) { char log[2048]; glGetProgramInfoLog(s.prog, sizeof log, NULL, log); fprintf(stderr, "[dk-shim] %s\n", log); bad("shader"); }
    memcpy(o, &s, sizeof s); free(src);
}
bool dkShaderIsValid(DkShader const *o) { return ((const Sh *)(const void *)o)->prog != 0; }

/* ---- binds ---- */
void dkCmdBufBindShaders(DkCmdBuf c, uint32_t mask, DkShader const *const sh[], uint32_t n)
{ words(c, 30); (void)mask; for (uint32_t i = 0; i < n; ++i) { Sh *s = (Sh *)(void *)sh[i]; if (s->frag) B.fs = s; else B.vs = s; } }
void dkCmdBufBindUniformBuffers(DkCmdBuf c, DkStage st, uint32_t id, DkBufExtents const e[], uint32_t n)
{ words(c, 6); (void)id; (void)n; B.ubo = e[0].addr; if ((e[0].addr | e[0].size) & 0xFF) bad("uniform alignment"); if (st == DkStage_Vertex) B.ubo_v = 1; else B.ubo_f = 1; }
void dkCmdBufBindImageDescriptorSet(DkCmdBuf c, DkGpuAddr a, uint32_t n) { words(c, 4); (void)n; if (a & 31) bad("descriptor alignment"); B.imgs = a; }
void dkCmdBufBindSamplerDescriptorSet(DkCmdBuf c, DkGpuAddr a, uint32_t n) { words(c, 4); (void)n; B.smps = a; }
void dkCmdBufBindTextures(DkCmdBuf c, DkStage st, uint32_t f, DkResHandle const h[], uint32_t n) { words(c, 5); (void)st; (void)f; (void)n; B.h = h[0]; B.tex = 1; }
void dkCmdBufBindRasterizerState(DkCmdBuf c, DkRasterizerState const *r) { words(c, 10); if (r->cullMode != DkFace_None) bad("culling"); B.raster = 1; }
void dkCmdBufBindMultisampleState(DkCmdBuf c, DkMultisampleState const *m) { words(c, 10); (void)m; }
void dkCmdBufBindColorState(DkCmdBuf c, DkColorState const *s) { words(c, 10); B.blend_on = s->blendEnableMask & 1; B.color = 1; }
static GLenum bf(DkBlendFactor f)
{ return f == DkBlendFactor_Zero ? GL_ZERO : f == DkBlendFactor_One ? GL_ONE : f == DkBlendFactor_ConstAlpha ? GL_CONSTANT_ALPHA : (bad("blend factor"), GL_ONE); }
void dkCmdBufBindBlendStates(DkCmdBuf c, uint32_t id, DkBlendState const s[], uint32_t n)
{
    words(c, 10); (void)id; (void)n; B.blend_state = 1;
    glBlendEquationSeparate(s->colorBlendOp == DkBlendOp_RevSub ? GL_FUNC_REVERSE_SUBTRACT : GL_FUNC_ADD, GL_FUNC_ADD);
    glBlendFuncSeparate(bf(s->srcColorBlendFactor), bf(s->dstColorBlendFactor), bf(s->srcAlphaBlendFactor), bf(s->dstAlphaBlendFactor));
}
void dkCmdBufSetBlendConst(DkCmdBuf c, float r, float g, float b, float a) { words(c, 5); glBlendColor(r, g, b, a); }
void dkCmdBufBindColorWriteState(DkCmdBuf c, DkColorWriteState const *w)
{ words(c, 9); GLboolean on = (w->masks & 15) != 0; glColorMask(on, on, on, on); B.cw = 1; }
static GLenum so(int o) { return o == DkStencilOp_Keep ? GL_KEEP : o == DkStencilOp_Replace ? GL_REPLACE : o == DkStencilOp_Invert ? GL_INVERT : (bad("stencil op"), GL_KEEP); }
static GLenum s_cmp;
void dkCmdBufBindDepthStencilState(DkCmdBuf c, DkDepthStencilState const *d)
{
    words(c, 14); B.depth = 1; B.stencil_on = d->stencilTestEnable; B.stencil_ref = 0;
    if (d->depthTestEnable || d->depthWriteEnable) bad("depth");
    if (!d->stencilTestEnable) return;
    s_cmp = d->stencilFrontCompareOp == DkCompareOp_Equal ? GL_EQUAL : d->stencilFrontCompareOp == DkCompareOp_Always ? GL_ALWAYS : (bad("compare"), GL_ALWAYS);
    glStencilOp(so(d->stencilFrontFailOp), so(d->stencilFrontDepthFailOp), so(d->stencilFrontPassOp));
}
void dkCmdBufSetStencil(DkCmdBuf c, DkFace f, uint8_t mask, uint8_t ref, uint8_t fm)
{ words(c, 7); (void)f; glStencilMask(mask); glStencilFunc(s_cmp, ref, fm); B.stencil_ref = 1; }
void dkCmdBufBindVtxAttribState(DkCmdBuf c, DkVtxAttribState const a[], uint32_t n)
{
    words(c, 17); B.attr = 1;
    for (uint32_t i = 0; i < 16; ++i) {
        if (i >= n) { glDisableVertexAttribArray(i); continue; }
        int k = a[i].size == DkVtxAttribSize_1x32 ? 1 : a[i].size == DkVtxAttribSize_2x32 ? 2 : a[i].size == DkVtxAttribSize_4x32 ? 4 : (bad("attrib"), 1);
        glEnableVertexAttribArray(i); glVertexAttribFormat(i, k, GL_FLOAT, GL_FALSE, a[i].offset); glVertexAttribBinding(i, 0);
    }
    if (!n) B.stride = 0;
}
void dkCmdBufBindVtxBufferState(DkCmdBuf c, DkVtxBufferState const b[], uint32_t n) { words(c, 5); (void)n; B.stride = b->stride; }
void dkCmdBufBindVtxBuffers(DkCmdBuf c, uint32_t f, DkBufExtents const e[], uint32_t n) { words(c, 8); (void)f; (void)n; B.vb = e[0].addr; B.vbuf = 1; }

void dkCmdBufBindRenderTargets(DkCmdBuf c, DkImageView const *const t[], uint32_t n, DkImageView const *d)
{
    words(c, 40); (void)n;
    B.rt = IMG(t[0]->pImage); B.ds = d ? IMG(d->pImage) : NULL;
    if (!(B.rt->l.flags & DkImageFlags_UsageRender)) bad("target without UsageRender");
    if (!B.rt->fbo) glCreateFramebuffers(1, &B.rt->fbo);
    glNamedFramebufferTexture(B.rt->fbo, GL_COLOR_ATTACHMENT0, B.rt->tex, 0);
    glNamedFramebufferTexture(B.rt->fbo, GL_DEPTH_STENCIL_ATTACHMENT, B.ds ? B.ds->tex : 0, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, B.rt->fbo);
}
void dkCmdBufSetViewports(DkCmdBuf c, uint32_t f, DkViewport const v[], uint32_t n)
{ words(c, 16); (void)f; (void)n; glViewportIndexedf(0, v->x, v->y, v->width, v->height); B.vp = 1; }
void dkCmdBufSetScissors(DkCmdBuf c, uint32_t f, DkScissor const s[], uint32_t n)
{ words(c, 5); (void)f; (void)n; glEnable(GL_SCISSOR_TEST); glScissor((int)s->x, (int)s->y, (int)s->width, (int)s->height); B.sc = 1; }
void dkCmdBufPushConstants(DkCmdBuf c, DkGpuAddr a, uint32_t size, uint32_t off, uint32_t n, const void *d)
{ words(c, 8 + n / 4); if (off + n > size) bad("push"); memcpy((void *)(uintptr_t)(a + off), d, n); }
void dkCmdBufClearColor(DkCmdBuf c, uint32_t t, uint32_t m, const void *v)
{ words(c, 8); (void)t; (void)m; if (!B.rt || !B.sc || !B.cw) bad("clear without state"); glClearBufferfv(GL_COLOR, 0, v); B.rt->drawn = 1; }
void dkCmdBufClearDepthStencil(DkCmdBuf c, bool cd, float d, uint8_t m, uint8_t s)
{ words(c, 6); (void)cd; glStencilMask(m); glDepthMask(1); glClearBufferfi(GL_DEPTH_STENCIL, 0, d, s); glDepthMask(0); }

static int samples(GLuint p)
{
    return glGetUniformLocation(p, "u_src") >= 0 || glGetUniformLocation(p, "u_vram") >= 0 ||
           glGetUniformLocation(p, "u_hr") >= 0;
}

void dkCmdBufDraw(DkCmdBuf c, DkPrimitive p, uint32_t n, uint32_t inst, uint32_t first, uint32_t fi)
{
    static GLuint pipe, ubo, vbo;
    if (s_null) return;
    words(c, 12); (void)inst; (void)fi; s_list_draws++;
    if (p != DkPrimitive_Triangles) bad("primitive");
    if (!B.rt || !B.vs || !B.fs || !B.ubo_v || !B.ubo_f || !B.raster || !B.color || !B.cw || !B.depth || !B.vp || !B.sc || !B.attr ||
        (B.blend_on && !B.blend_state) || (B.stencil_on && (!B.stencil_ref || !B.ds)) || (B.stride && !B.vbuf)) { bad("draw with something unbound"); return; }
    if (!pipe) { glCreateProgramPipelines(1, &pipe); glCreateBuffers(1, &ubo); glCreateBuffers(1, &vbo); }
    glUseProgramStages(pipe, GL_VERTEX_SHADER_BIT, B.vs->prog); glUseProgramStages(pipe, GL_FRAGMENT_SHADER_BIT, B.fs->prog);
    glBindProgramPipeline(pipe);
    if (B.tex) {
        Img *i = *(Img **)(uintptr_t)(B.imgs + (B.h & 0xFFFFF) * sizeof(DkImageDescriptor));
        GLuint s = *(GLuint *)(uintptr_t)(B.smps + (B.h >> 20) * sizeof(DkSamplerDescriptor));
        /* The untextured program leaves the old texture bound, unread. */
        if (samples(B.fs->prog)) {
            if (i->drawn) bad("sampling an image drawn since the last barrier");
            if (i->copied) bad("sampling an image copied since the last barrier");
            if (i == B.rt) bad("sampling the render target");
        }
        glBindTextureUnit(0, i->tex); glBindSampler(0, s);
    } else if (samples(B.fs->prog)) bad("no texture bound");
    if (B.rt->copied) bad("drawing to an image copied since the last barrier");
    glNamedBufferData(ubo, 256, (void *)(uintptr_t)B.ubo, GL_STREAM_DRAW);
    glBindBufferBase(GL_UNIFORM_BUFFER, 0, ubo);
    if (B.stride) {
        glNamedBufferData(vbo, (GLsizeiptr)n * B.stride, (void *)(uintptr_t)(B.vb + (uint64_t)first * B.stride), GL_STREAM_DRAW);
        glBindVertexBuffer(0, vbo, 0, (GLsizei)B.stride); first = 0;
    }
    if (B.blend_on) glEnable(GL_BLEND); else glDisable(GL_BLEND);
    if (B.stencil_on) glEnable(GL_STENCIL_TEST); else glDisable(GL_STENCIL_TEST);
    glDrawArrays(GL_TRIANGLES, (GLint)first, (GLsizei)n);
    B.rt->drawn = 1;
}

/* ---- copies ---- */
static void fmt_of(const Img *i, GLenum *f, GLenum *t)
{
    if (i->l.fmt == DkImageFormat_R16_Uint) { *f = GL_RED_INTEGER; *t = GL_UNSIGNED_SHORT; }
    else { *f = i->l.fmt == DkImageFormat_BGRA8_Unorm ? GL_BGRA : GL_RGBA; *t = GL_UNSIGNED_BYTE; }
}
void dkCmdBufCopyBufferToImage(DkCmdBuf c, DkCopyBuf const *s, DkImageView const *v, DkImageRect const *r, uint32_t fl)
{
    if (s_null) return;
    words(c, 60); (void)fl; Img *i = IMG(v->pImage); GLenum f, t; fmt_of(i, &f, &t);
    if (i->drawn) bad("copy over an image drawn since the last barrier");
    if (s->rowLength || (s->addr & 63)) bad("copy source");
    glTextureSubImage2D(i->tex, 0, (int)r->x, (int)r->y, (int)r->width, (int)r->height, f, t, (void *)(uintptr_t)s->addr);
    i->copied = 1;
}
void dkCmdBufCopyImageToBuffer(DkCmdBuf c, DkImageView const *v, DkImageRect const *r, DkCopyBuf const *d, uint32_t fl)
{
    words(c, 60); (void)fl; Img *i = IMG(v->pImage); GLenum f, t; fmt_of(i, &f, &t);
    if (i->drawn || i->copied) bad("reading an image back without a barrier");
    glGetTextureSubImage(i->tex, 0, (int)r->x, (int)r->y, 0, (int)r->width, (int)r->height, 1, f, t,
                         (int)(r->width * r->height * 4), (void *)(uintptr_t)d->addr);
}
void dkCmdBufCopyImage(DkCmdBuf c, DkImageView const *sv, DkImageRect const *sr, DkImageView const *dv, DkImageRect const *dr, uint32_t fl)
{
    if (s_null) return;
    words(c, 60); (void)fl; Img *s = IMG(sv->pImage), *d = IMG(dv->pImage);
    if (s->drawn || s->copied || d->drawn) bad("image copy without a barrier");
    if (((s->l.flags | d->l.flags) & DkImageFlags_HwCompression) && !(s->l.flags & d->l.flags & DkImageFlags_Usage2DEngine)) bad("compressed copy without Usage2DEngine");
    if (sr->width != dr->width || sr->height != dr->height) bad("copy size");
    glCopyImageSubData(s->tex, GL_TEXTURE_2D, 0, (int)sr->x, (int)sr->y, 0, d->tex, GL_TEXTURE_2D, 0, (int)dr->x, (int)dr->y, 0, (int)sr->width, (int)sr->height, 1);
    d->copied = 1;
}

/* ---- the screen ---- */
DkSwapchain dkSwapchainCreate(DkSwapchainMaker const *m)
{ struct tag_DkSwapchain *s = calloc(1, sizeof *s); s->n = (int)m->numImages; for (int i = 0; i < s->n; ++i) s->img[i] = m->pImages[i]; return s; }
void dkSwapchainDestroy(DkSwapchain s) { free(s); }
void dkSwapchainSetSwapInterval(DkSwapchain s, uint32_t n) { (void)s; (void)n; }
int dkQueueAcquireImage(DkQueue q, DkSwapchain s) { (void)q; s->next = (s->next + 1) % s->n; return s->next; }
/* Main-thread cost a frame, in hardware counts: they do not change with the
 * laptop's clock as milliseconds do. DKSHIM_FRAMES=n ends the run there. */
static long long counter(int fd) { long long v = 0; if (read(fd, &v, 8) != 8) v = 0; return v; }
static void count_frame(void)
{
    static int fi = -2, fc, n, total, limit; static long long li, lc, si, sc, ti, tc, worst; static Uint64 start;
    if (fi == -2) {
        struct perf_event_attr a; memset(&a, 0, sizeof a);
        a.size = sizeof a; a.type = PERF_TYPE_HARDWARE; a.exclude_kernel = 1;
        a.config = PERF_COUNT_HW_INSTRUCTIONS; fi = (int)syscall(SYS_perf_event_open, &a, 0, -1, -1, 0);
        a.config = PERF_COUNT_HW_CPU_CYCLES;   fc = (int)syscall(SYS_perf_event_open, &a, 0, -1, -1, 0);
        const char *e = getenv("DKSHIM_FRAMES"); limit = e ? atoi(e) : 0; start = SDL_GetTicks64();
        return;
    }
    long long i = counter(fi), c = counter(fc), d = c - lc;
    if (li) { si += i - li; sc += d; if (d > worst) worst = d; ++n; ++total; }
    li = i; lc = c;
    if (n == 600) {
        ti += si; tc += sc;
        fprintf(stderr, "[dk-shim] frames %5d: %.2f M instructions, %.2f M cycles a frame, worst %.1f M\n", total,
                (double)si / n / 1e6, (double)sc / n / 1e6, (double)worst / 1e6);
        si = sc = worst = 0; n = 0;
        if (limit && total >= limit) {
            fprintf(stderr, "[dk-shim] ALL %d frames: %.2f M instructions, %.2f M cycles a frame, %.1f fps uncapped, %d rule breaks\n", total,
                    (double)ti / total / 1e6, (double)tc / total / 1e6, total * 1e3 / (double)(SDL_GetTicks64() - start), s_errors);
            exit(0);
        }
    }
}

void dkQueuePresentImage(DkQueue q, DkSwapchain s, int slot)
{
    count_frame();
    if (s_null) return;
    (void)q; Img *i = IMG(s->img[slot]); int w, h;
    SDL_GL_GetDrawableSize(s_win, &w, &h);
    glDisable(GL_SCISSOR_TEST); glColorMask(1, 1, 1, 1);
    glBlitNamedFramebuffer(i->fbo, 0, 0, 0, (int)i->l.w, (int)i->l.h, 0, h, w, 0, GL_COLOR_BUFFER_BIT, w == (int)i->l.w ? GL_NEAREST : GL_LINEAR);
    SDL_GL_SwapWindow(s_win);
    /* DKSHIM_SHOT=path: create path.req and the next screen is saved there. */
    static const char *shot; static char req[512];
    if (!shot) { shot = getenv("DKSHIM_SHOT"); if (!shot) shot = ""; snprintf(req, sizeof req, "%s.req", shot); }
    FILE *f;
    if (*shot && (f = fopen(req, "r"))) {
        fclose(f);
        uint8_t *px = malloc(i->l.w * i->l.h * 3);
        glGetTextureImage(i->tex, 0, GL_RGB, GL_UNSIGNED_BYTE, (int)(i->l.w * i->l.h * 3), px);
        if ((f = fopen(shot, "wb"))) { fprintf(f, "P6 %u %u 255\n", i->l.w, i->l.h); fwrite(px, 3, i->l.w * i->l.h, f); fclose(f); }
        free(px); remove(req);
    }
    i->drawn = 0;
    /* Its contents are undefined the next time round. */
    const uint8_t pink[4] = { 255, 0, 255, 255 }; glClearTexImage(i->tex, 0, GL_RGBA, GL_UNSIGNED_BYTE, pink);
}

/* ---- the start guard, which switch_platform.c has on the Switch ---- */
int  bbs_dk_allowed(void) { return 1; }
void bbs_dk_presented(void) {}
void bbs_dk_failed(void) {}
