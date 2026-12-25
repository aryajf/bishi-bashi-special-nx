/* Update from the menu: the .nro attached to the latest GitHub release of the
 * repository named in github.txt (beside the game):
 *     token=github_pat_...      a fine-grained token, read-only on that repo
 *     repo=owner/name           optional
 * The token stays on the card: it is never logged, built in, or sent anywhere
 * but api.github.com. The new file is checked before it replaces the old one,
 * which is kept as .bak. */
#include <curl/curl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bbs_menu.h"
#include "psx_sha256.h"

#define CONFIG_FILE "github.txt"
#ifndef BBS_UPDATE_REPO
#define BBS_UPDATE_REPO ""
#endif

#ifdef __SWITCH__
const char *bbs_exe_path(void);
static const char *api_base(void) { return "https://api.github.com"; }
static const char *target_path(void) { return bbs_exe_path(); }
#else
static const char *api_base(void)
{
    const char *e = getenv("BBS_UPDATE_API");            /* tests: a local server */
    return e ? e : "https://api.github.com";
}
static const char *target_path(void)
{
    const char *e = getenv("BBS_UPDATE_TARGET");
    return e ? e : "bishi-bashi-special-nx.nro";
}
#endif

typedef struct { char repo[128], token[256]; } Config;

static void trim(char *s)
{
    size_t n = strlen(s);
    while (n && strchr(" \t\r\n\"'", s[n - 1])) s[--n] = '\0';
    size_t i = strspn(s, " \t\"'");
    if (i) memmove(s, s + i, strlen(s + i) + 1);
}

static int config_load(Config *c, char *err, size_t n)
{
    memset(c, 0, sizeof *c);
    snprintf(c->repo, sizeof c->repo, "%s", BBS_UPDATE_REPO);
    FILE *f = fopen(CONFIG_FILE, "r");
    if (!f) { snprintf(err, n, "FILE github.txt BELUM ADA"); return 0; }
    char line[320];
    while (fgets(line, sizeof line, f)) {
        char *p = line;
        if ((unsigned char)p[0] == 0xEF && (unsigned char)p[1] == 0xBB && (unsigned char)p[2] == 0xBF) p += 3;
        trim(p);
        char *eq = strchr(p, '=');
        if (*p == '#' || !eq) continue;
        *eq = '\0';
        char *v = eq + 1;
        trim(p); trim(v);
        if (!strcmp(p, "repo") && *v) snprintf(c->repo, sizeof c->repo, "%s", v);
        if (!strcmp(p, "token")) snprintf(c->token, sizeof c->token, "%s", v);
    }
    fclose(f);
    if (!strchr(c->repo, '/')) { snprintf(err, n, "ISI repo=pemilik/nama DI github.txt"); return 0; }
    return 1;
}

typedef struct { char *p; size_t n, max; FILE *f; } Sink;

static size_t sink_write(char *data, size_t size, size_t count, void *user)
{
    Sink *s = user;
    size_t len = size * count;
    if (s->n + len > s->max) return 0;
    if (s->f) {
        if (fwrite(data, 1, len, s->f) != len) return 0;
    } else {
        char *p = realloc(s->p, s->n + len + 1);
        if (!p) return 0;
        s->p = p;
        memcpy(p + s->n, data, len);
        p[s->n + len] = '\0';
    }
    s->n += len;
    return len;
}

static BbsProgress s_progress;
static long long s_total;

static int on_progress(void *user, curl_off_t dt, curl_off_t dn, curl_off_t ut, curl_off_t un)
{
    (void)user; (void)ut; (void)un;
    return s_progress ? s_progress((long long)dn, dt > 0 ? (long long)dt : s_total) : 0;
}

/* One GET, redirects not followed: the token must not travel to another host.
 * Returns the HTTP status, 0 if the transfer failed. */
static long get(const char *url, const char *token, const char *accept, Sink *out,
                char *redirect, size_t rn, char *err, size_t n)
{
    static int inited;
    if (!inited) { curl_global_init(CURL_GLOBAL_DEFAULT); inited = 1; }
    CURL *c = curl_easy_init();
    if (!c) { snprintf(err, n, "CURL TIDAK BISA DIMULAI"); return 0; }
    char auth[300], acc[96];
    struct curl_slist *h = NULL;
    snprintf(acc, sizeof acc, "Accept: %s", accept);
    h = curl_slist_append(h, acc);
    if (token && *token) {
        snprintf(auth, sizeof auth, "Authorization: Bearer %s", token);
        h = curl_slist_append(h, auth);
    }
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, h);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "bbs-updater");
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 100L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, 30L);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, sink_write);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, out);
    curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, on_progress);
    curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
    CURLcode rc = curl_easy_perform(c);
    long code = 0;
    if (rc == CURLE_OK) {
        curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
        char *to = NULL;
        curl_easy_getinfo(c, CURLINFO_REDIRECT_URL, &to);
        if (redirect) snprintf(redirect, rn, "%s", to ? to : "");
    } else {
        snprintf(err, n, "%s", rc == CURLE_ABORTED_BY_CALLBACK ? "DIBATALKAN" : curl_easy_strerror(rc));
        fprintf(stderr, "[update] curl %d: %s\n", (int)rc, curl_easy_strerror(rc));
    }
    curl_slist_free_all(h);
    curl_easy_cleanup(c);
    return code;
}

/* The value of "key": in [p, end): a string, or a number as text. */
static int json_value(const char *p, const char *end, const char *key, char *out, size_t n)
{
    char pat[48];
    snprintf(pat, sizeof pat, "\"%s\"", key);
    const char *q = strstr(p, pat);
    if (!q || q >= end) return 0;
    q += strlen(pat);
    while (*q == ' ' || *q == ':' || *q == '\n') ++q;
    int quoted = *q == '"';
    if (quoted) ++q;
    size_t i = 0;
    while (*q && (quoted ? *q != '"' : (*q >= '0' && *q <= '9')) && i + 1 < n) {
        if (*q == '\\' && q[1]) ++q;
        out[i++] = *q++;
    }
    out[i] = '\0';
    return i > 0;
}

static int newer(const char *tag, const char *current)
{
    int a[3] = { 0 }, b[3] = { 0 };
    while (*tag && (*tag < '0' || *tag > '9')) ++tag;
    sscanf(tag, "%d.%d.%d", &a[0], &a[1], &a[2]);
    sscanf(current, "%d.%d.%d", &b[0], &b[1], &b[2]);
    for (int i = 0; i < 3; ++i)
        if (a[i] != b[i]) return a[i] > b[i];
    return 0;
}

int bbs_update_check(const char *current, BbsRelease *r, char *err, size_t n)
{
    Config cfg;
    memset(r, 0, sizeof *r);
    if (!config_load(&cfg, err, n)) return -1;
    char url[384];
    snprintf(url, sizeof url, "%s/repos/%s/releases/latest", api_base(), cfg.repo);
    Sink body = { .max = 1u << 20 };
    s_progress = NULL;
    long code = get(url, cfg.token, "application/vnd.github+json", &body, NULL, 0, err, n);
    fprintf(stderr, "[update] latest release of %s: HTTP %ld\n", cfg.repo, code);
    if (code != 200 || !body.p) {
        if (code == 401) snprintf(err, n, "TOKEN SALAH ATAU KEDALUWARSA (401)");
        else if (code == 403) snprintf(err, n, "DITOLAK GITHUB (403)");
        else if (code == 404) snprintf(err, n, "REPO/RELEASE TIDAK ADA ATAU TOKEN TIDAK BOLEH (404)");
        else if (code) snprintf(err, n, "GITHUB MENJAWAB HTTP %ld", code);
        free(body.p);
        return -1;
    }
    const char *end = body.p + body.n;
    int result = -1;
    if (!json_value(body.p, end, "tag_name", r->tag, sizeof r->tag)) {
        snprintf(err, n, "JAWABAN GITHUB TIDAK DIKENALI");
    } else if (!newer(r->tag, current)) {
        result = 0;
    } else {
        snprintf(err, n, "RELEASE %s TIDAK PUNYA FILE .NRO", r->tag);
        const char *mark = "/releases/assets/";
        for (const char *a = strstr(body.p, mark); a; a = strstr(a + 1, mark)) {
            const char *next = strstr(a + 1, mark), *stop = next ? next : end;
            char name[128], size[24], digest[80] = "";
            if (!json_value(a, stop, "name", name, sizeof name)) continue;
            size_t len = strlen(name);
            if (len < 4 || strcmp(name + len - 4, ".nro")) continue;
            if (!json_value(a, stop, "size", size, sizeof size)) continue;
            const char *start = a;
            while (start > body.p && start[-1] != '"') --start;
            size_t ul = strcspn(start, "\"");
            if (ul >= sizeof r->url) continue;
            memcpy(r->url, start, ul);
            r->url[ul] = '\0';
            snprintf(r->name, sizeof r->name, "%s", name);
            r->size = atoll(size);
            if (json_value(a, stop, "digest", digest, sizeof digest) && !strncmp(digest, "sha256:", 7))
                snprintf(r->sha256, sizeof r->sha256, "%s", digest + 7);
            result = 1;
            break;
        }
    }
    free(body.p);
    return result;
}

static int verify(const char *path, const BbsRelease *r, char *err, size_t n)
{
    FILE *f = fopen(path, "rb");
    if (!f) { snprintf(err, n, "FILE UNDUHAN HILANG"); return 0; }
    static uint8_t buf[65536];
    psx_sha256_ctx sha;
    psx_sha256_init(&sha);
    long long total = 0;
    int magic = 0;
    size_t got;
    while ((got = fread(buf, 1, sizeof buf, f)) > 0) {
        if (!total) magic = got > 20 && !memcmp(buf + 16, "NRO0", 4);
        psx_sha256_update(&sha, buf, got);
        total += (long long)got;
    }
    fclose(f);
    uint8_t d[32];
    char hex[65];
    psx_sha256_final(&sha, d);
    for (int i = 0; i < 32; ++i) snprintf(hex + i * 2, 3, "%02x", d[i]);
    if (total != r->size) snprintf(err, n, "UKURAN FILE TIDAK COCOK");
    else if (!magic) snprintf(err, n, "BUKAN FILE NRO");
    else if (r->sha256[0] && strcmp(hex, r->sha256)) snprintf(err, n, "CHECKSUM TIDAK COCOK");
    else return 1;
    return 0;
}

int bbs_update_install(const BbsRelease *r, BbsProgress progress, char *err, size_t n)
{
    Config cfg;
    if (!config_load(&cfg, err, n)) return -1;
    /* The asset address GitHub gave must be its own API: the token goes there. */
    size_t base = strlen(api_base());
    if (strncmp(r->url, api_base(), base) || r->url[base] != '/') {
        snprintf(err, n, "ALAMAT FILE BUKAN DARI GITHUB");
        return -1;
    }
    char path[512], next[520], bak[520], to[2048] = "";
    snprintf(path, sizeof path, "%s", target_path());
    snprintf(next, sizeof next, "%s.new", path);
    snprintf(bak, sizeof bak, "%s.bak", path);
    Sink file = { .max = 256u << 20, .f = fopen(next, "wb") };
    if (!file.f) { snprintf(err, n, "TIDAK BISA MENULIS KE SD CARD"); return -1; }
    s_progress = progress;
    s_total = r->size;
    long code = get(r->url, cfg.token, "application/octet-stream", &file, to, sizeof to, err, n);
    if ((code == 302 || code == 301 || code == 307) && *to) {
#ifdef __SWITCH__
        if (strncmp(to, "https://", 8)) code = 0;
        else
#endif
        {
            fflush(file.f);
            fclose(file.f);
            file.f = fopen(next, "wb");
            file.n = 0;
            code = file.f ? get(to, NULL, "application/octet-stream", &file, NULL, 0, err, n) : 0;
        }
    }
    int closed = file.f ? fclose(file.f) : EOF;
    s_progress = NULL;
    if (code != 200 || closed) {
        if (code && code != 200) snprintf(err, n, "UNDUH GAGAL: HTTP %ld", code);
        else if (code == 200) snprintf(err, n, "SD CARD PENUH?");
        remove(next);
        return -1;
    }
    if (!verify(next, r, err, n)) { remove(next); return -1; }
    remove(bak);
    if (rename(path, bak)) {
        FILE *old = fopen(path, "rb");
        if (old) { fclose(old); snprintf(err, n, "TIDAK BISA MENGGANTI FILE LAMA"); remove(next); return -1; }
    }
    if (rename(next, path)) {
        rename(bak, path);
        snprintf(err, n, "TIDAK BISA MEMASANG FILE BARU");
        return -1;
    }
    fprintf(stderr, "[update] installed %s\n", r->tag);
    return 0;
}
