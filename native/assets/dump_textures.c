/* Offline ROM texture dumper for Lorule / Citra / Azahar texture packs.
 *
 * Walks the user's decrypted 3DS ROM (RomFS -> .szs/.arc SARC archives -> .bch / .bclim / .bflim),
 * computes CityHash64 on the raw level-0 PICA texture bytes, and exports missing (or all) textures
 * named tex1_<w>x<h>_<CityHash64>_<PICA_format>_mip0.png plus a manifest.csv catalog.
 *
 * Usage:
 *   dump_textures <rom.3ds> <out_dir> [--pack <existing_pack_dir>] [--all]
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#define MKDIR(d) _mkdir(d)
#else
#define MKDIR(d) mkdir(d, 0755)
#endif

#include "../render/cityhash.h"
#include "bch.h"
#include "png.h"
#include "romfs.h"
#include "sarc.h"
#include "texture.h"
#include "yaz0.h"

typedef struct {
    uint64_t hash;
    int fmt, w, h;
    uint8_t used;
} SeenEntry;

static SeenEntry *g_seen;
static size_t g_seen_cap, g_seen_n;

static const char *g_out_dir;
static char g_pack_dir[1500];
static int g_have_pack;
static int g_dump_all;
static int g_flip_for_gl;
static FILE *g_manifest;

static long g_total_seen, g_unique, g_in_pack, g_dumped, g_failed;

static int file_exists(const char *p) {
    FILE *f = fopen(p, "rb");
    if (!f) return 0;
    fclose(f);
    return 1;
}

static int mkdirs(const char *path) {
    char tmp[1500];
    snprintf(tmp, sizeof tmp, "%s", path);
    size_t len = strlen(tmp);
    while (len > 1 && (tmp[len - 1] == '/' || tmp[len - 1] == '\\')) tmp[--len] = 0;
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/' || *p == '\\') {
            if (p - tmp == 2 && tmp[1] == ':') continue;
            char sep = *p;
            *p = 0;
            if (MKDIR(tmp) && errno != EEXIST) return -1;
            *p = sep;
        }
    }
    return MKDIR(tmp) && errno != EEXIST ? -1 : 0;
}

static char *slurp_text(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = sz > 0 ? (char *)malloc((size_t)sz + 1) : NULL;
    if (b) {
        if (fread(b, 1, (size_t)sz, f) != (size_t)sz) {
            free(b);
            b = NULL;
        } else {
            b[sz] = 0;
        }
    }
    fclose(f);
    return b;
}

static int json_flag(const char *js, const char *key, int dflt) {
    const char *p = strstr(js, key);
    if (!p) return dflt;
    p = strchr(p, ':');
    if (!p) return dflt;
    while (*++p == ' ' || *p == '\t') {}
    return !strncmp(p, "true", 4) ? 1 : !strncmp(p, "false", 5) ? 0 : dflt;
}

static int try_pack_dir(const char *base, const char *sub) {
    char probe[1700];
    snprintf(probe, sizeof probe, "%s%s%s/pack.json", base, sub[0] ? "/" : "", sub);
    if (!file_exists(probe)) return 0;
    snprintf(g_pack_dir, sizeof g_pack_dir, "%s%s%s", base, sub[0] ? "/" : "", sub);
    return 1;
}

static void resolve_pack(const char *arg) {
    static const char *const ids[] = {"00040000000EC300", "00040000000EC400", "00040000000EBF00", "00040000000EC200", NULL};
    char base[1200];
    snprintf(base, sizeof base, "%s", arg);
    size_t bl = strlen(base);
    while (bl > 1 && (base[bl - 1] == '/' || base[bl - 1] == '\\')) base[--bl] = 0;

    int found = try_pack_dir(base, "");
    for (int i = 0; !found && ids[i]; i++) {
        char sub[256];
        snprintf(sub, sizeof sub, "user/load/textures/%s", ids[i]); if ((found = try_pack_dir(base, sub))) break;
        snprintf(sub, sizeof sub, "load/textures/%s", ids[i]);      if ((found = try_pack_dir(base, sub))) break;
        snprintf(sub, sizeof sub, "textures/%s", ids[i]);           if ((found = try_pack_dir(base, sub))) break;
        snprintf(sub, sizeof sub, "%s", ids[i]);                    if ((found = try_pack_dir(base, sub))) break;
    }
    if (!found) snprintf(g_pack_dir, sizeof g_pack_dir, "%s", base);
    g_have_pack = 1;

    char pj[1700];
    snprintf(pj, sizeof pj, "%s/pack.json", g_pack_dir);
    char *js = slurp_text(pj);
    if (js) {
        int flip_png = json_flag(js, "\"flip_png_files\"", 1);
        g_flip_for_gl = flip_png ? 0 : 1;
        free(js);
    }
    printf("Existing pack: %s (flip_png_files=%s)\n", g_pack_dir, g_flip_for_gl ? "false" : "true");
}

static int seen_insert(uint64_t hash, int fmt, int w, int h) {
    if (g_seen_n * 2 >= g_seen_cap) {
        size_t oc = g_seen_cap, nc = oc ? oc * 2 : 8192;
        SeenEntry *old = g_seen;
        g_seen = (SeenEntry *)calloc(nc, sizeof *g_seen);
        if (!g_seen) abort();
        g_seen_cap = nc;
        g_seen_n = 0;
        for (size_t i = 0; i < oc; i++)
            if (old[i].used) seen_insert(old[i].hash, old[i].fmt, old[i].w, old[i].h);
        free(old);
    }
    uint64_t key = hash ^ ((uint64_t)(uint32_t)fmt << 48) ^ ((uint64_t)(uint32_t)w << 16) ^ (uint64_t)(uint32_t)h;
    size_t i = (size_t)(key * 0x9E3779B97F4A7C15ull >> 20) & (g_seen_cap - 1);
    while (g_seen[i].used) {
        if (g_seen[i].hash == hash && g_seen[i].fmt == fmt && g_seen[i].w == w && g_seen[i].h == h)
            return 0;
        i = (i + 1) & (g_seen_cap - 1);
    }
    g_seen[i] = (SeenEntry){hash, fmt, w, h, 1};
    g_seen_n++;
    return 1;
}

static void write_csv_field(FILE *f, const char *s) {
    fputc('"', f);
    for (; s && *s; s++) {
        if (*s == '"') fputc('"', f);
        fputc(*s, f);
    }
    fputc('"', f);
}

static void emit_texture(const char *src_path, const char *tex_name, int fmt, int w, int h,
                         const uint8_t *raw, size_t rawsize) {
    if (!raw || rawsize == 0 || w <= 0 || h <= 0) return;
    g_total_seen++;
    uint64_t hash = city_hash64(raw, rawsize);
    if (!seen_insert(hash, fmt, w, h)) return;
    g_unique++;

    char fname[128];
    snprintf(fname, sizeof fname, "tex1_%dx%d_%016llX_%d_mip0.png", w, h, (unsigned long long)hash, fmt);

    int in_pack = 0;
    if (g_have_pack) {
        char ppath[1800];
        snprintf(ppath, sizeof ppath, "%s/%s", g_pack_dir, fname);
        in_pack = file_exists(ppath);
    }
    if (in_pack) g_in_pack++;

    const char *status = in_pack ? "in_pack" : "dumped";
    if (!in_pack || g_dump_all) {
        uint8_t *rgba = (uint8_t *)malloc((size_t)w * (size_t)h * 4);
        if (!rgba || pica_tex_decode(raw, rawsize, fmt, w, h, rgba, g_flip_for_gl) != 0) {
            g_failed++;
            status = "decode_failed";
        } else {
            char opath[1800];
            snprintf(opath, sizeof opath, "%s/%s", g_out_dir, fname);
            if (png_write_rgba(opath, rgba, w, h) != 0) {
                g_failed++;
                status = "write_failed";
            } else {
                g_dumped++;
            }
        }
        free(rgba);
    }

    if (g_manifest) {
        write_csv_field(g_manifest, fname);
        fputc(',', g_manifest);
        write_csv_field(g_manifest, src_path);
        fputc(',', g_manifest);
        write_csv_field(g_manifest, tex_name ? tex_name : "");
        fprintf(g_manifest, ",%d,%d,%d,%s\n", w, h, fmt, status);
    }
}

static int lim_is(const uint8_t *buf, size_t n) {
    if (n < 0x28) return 0;
    const uint8_t *h = buf + n - 0x28;
    return (!memcmp(h, "FLIM", 4) || !memcmp(h, "CLIM", 4)) && !memcmp(h + 0x14, "imag", 4);
}

static void handle_bch(const char *src_path, const uint8_t *buf, size_t n) {
    BchFile f;
    if (bch_load(&f, buf, n) != 0) return;
    for (int i = 0; i < f.texture_count; i++) {
        const BchTexture *t = &f.textures[i];
        size_t sz = pica_tex_size(t->format, t->width, t->height);
        if (t->data && sz > 0 && sz <= t->size)
            emit_texture(src_path, t->name ? t->name : "", t->format, t->width, t->height, t->data, sz);
    }
    bch_free(&f);
}

static void handle_lim(const char *src_path, const char *entry_name, const uint8_t *buf, size_t n) {
    LimImage li;
    if (lim_parse(buf, n, &li) != 0) return;
    int rot = (li.flags & 0x0C) != 0;
    int w = rot ? li.stored_h : li.stored_w;
    int h = rot ? li.stored_w : li.stored_h;
    size_t sz = pica_tex_size(li.format, w, h);
    if (li.data && sz > 0 && sz <= li.size)
        emit_texture(src_path, entry_name ? entry_name : "", li.format, w, h, li.data, sz);
}

static void walk_blob(const char *src_path, const char *entry_name, const uint8_t *buf, size_t n, int depth) {
    if (depth > 8 || !buf || n < 4) return;
    if (yaz0_is(buf, n)) {
        size_t dn = 0;
        uint8_t *d = yaz0_decompress_alloc(buf, n, &dn);
        if (d) {
            walk_blob(src_path, entry_name, d, dn, depth + 1);
            free(d);
        }
        return;
    }
    if (sarc_is(buf, n)) {
        Sarc s;
        if (sarc_open(&s, buf, n) != 0) return;
        for (size_t i = 0; i < s.count; i++) {
            const SarcFile *sf = &s.files[i];
            char child[1024];
            if (sf->name && sf->name[0]) snprintf(child, sizeof child, "%s#%s", src_path, sf->name);
            else snprintf(child, sizeof child, "%s#%08x", src_path, sf->hash);
            walk_blob(child, sf->name ? sf->name : "", sf->data, sf->size, depth + 1);
        }
        sarc_close(&s);
        return;
    }
    if (bch_is(buf, n)) handle_bch(src_path, buf, n);
    else if (lim_is(buf, n)) handle_lim(src_path, entry_name, buf, n);
}

static int has_ext(const char *path, const char *ext) {
    size_t lp = strlen(path), le = strlen(ext);
    return lp >= le && !strcmp(path + lp - le, ext);
}

int main(int argc, char **argv) {
    const char *rom_path = NULL;
    const char *pack_arg = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--pack") && i + 1 < argc) pack_arg = argv[++i];
        else if (!strcmp(argv[i], "--all")) g_dump_all = 1;
        else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
            printf("Usage: %s <rom.3ds> <out_dir> [--pack <existing_pack_dir>] [--all]\n", argv[0]);
            return 0;
        } else if (!rom_path) rom_path = argv[i];
        else if (!g_out_dir) g_out_dir = argv[i];
        else {
            fprintf(stderr, "Unexpected argument: %s\n", argv[i]);
            return 1;
        }
    }
    if (!rom_path || !g_out_dir) {
        fprintf(stderr, "Usage: %s <rom.3ds> <out_dir> [--pack <existing_pack_dir>] [--all]\n", argv[0]);
        return 1;
    }
    if (mkdirs(g_out_dir) != 0) {
        fprintf(stderr, "Cannot create output directory '%s': %s\n", g_out_dir, strerror(errno));
        return 1;
    }
    if (pack_arg) resolve_pack(pack_arg);
    if (romfs_open(rom_path) != 0) return 1;

    char mpath[1800];
    snprintf(mpath, sizeof mpath, "%s/manifest.csv", g_out_dir);
    g_manifest = fopen(mpath, "w");
    if (g_manifest) fprintf(g_manifest, "filename,source_path,tex_name,width,height,format,status\n");

    size_t total_files = romfs_count();
    printf("RomFS: %zu files\n", total_files);
    for (size_t i = 0; i < total_files; i++) {
        const RomfsFile *rf = romfs_file(i);
        if (!has_ext(rf->path, ".bch") && !has_ext(rf->path, ".szs") && !has_ext(rf->path, ".arc") &&
            !has_ext(rf->path, ".bclim") && !has_ext(rf->path, ".bflim"))
            continue;
        size_t n = 0;
        uint8_t *b = romfs_read(rf->path, &n);
        if (!b) continue;
        const char *slash = strrchr(rf->path, '/');
        walk_blob(rf->path, slash ? slash + 1 : rf->path, b, n, 0);
        free(b);
    }

    if (g_manifest) fclose(g_manifest);
    romfs_close();
    free(g_seen);

    printf("Done: %ld textures seen, %ld unique, %ld already in pack, %ld dumped, %ld failed\n",
           g_total_seen, g_unique, g_in_pack, g_dumped, g_failed);
    printf("Manifest: %s\n", mpath);
    return 0;
}
