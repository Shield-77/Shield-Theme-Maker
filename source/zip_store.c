#include "zip_store.h"
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define ZIP_MAX 6
#define ZIP_CHUNK (64u*1024)
typedef struct { uint32_t crc, size, at; const char *name; } Item;
static uint32_t table[256];
static void init_crc(void) {
    if (table[1]) return;
    for (unsigned i = 0; i < 256; ++i) {
        uint32_t c = i;
        for (unsigned b = 0; b < 8; ++b) c = (c >> 1) ^ ((c & 1) ? 0xedb88320u : 0);
        table[i] = c;
    }
}
static uint32_t crc_next(uint32_t crc, const uint8_t *data, size_t size) {
    while (size--) crc = table[(crc ^ *data++) & 255] ^ (crc >> 8);
    return crc;
}
static bool w16(FILE *f, uint16_t v) {
    uint8_t p[2] = {(uint8_t)v, (uint8_t)(v>>8)};
    return fwrite(p, 1, 2, f) == 2;
}
static bool w32(FILE *f, uint32_t v) { return w16(f, (uint16_t)v) && w16(f, (uint16_t)(v>>16)); }
static uint16_t r16(const uint8_t *p) { return (uint16_t)p[0] | ((uint16_t)p[1]<<8); }
static uint32_t r32(const uint8_t *p) { return r16(p) | ((uint32_t)r16(p+2)<<16); }

static const char *entry_path(char path[512], const char *dir, const char *name,
                              const char *source) {
    if (source) return source;
    return snprintf(path, 512, "%s/%s", dir, name) < 512 ? path : NULL;
}

static long entry_size(const char *path) {
    struct stat st;
    if (stat(path, &st) == 0 && S_ISREG(st.st_mode) && st.st_size >= 0 && st.st_size <= LONG_MAX)
        return (long)st.st_size;
    FILE *file = fopen(path, "rb");
    if (!file) return -1;
    long size = fseek(file, 0, SEEK_END) == 0 ? ftell(file) : -1;
    fclose(file);
    return size;
}

bool zip_store_progress(const char *dest, const char *dir, const char *const *names,
                        const char *const *sources, size_t count,
                        ZipProgress progress, void *context) {
    if (!dest || !dir || !names || !count || count > ZIP_MAX) return false;
    init_crc();
    uint64_t total = 0, done = 0;
    uint32_t sizes[ZIP_MAX];
    for (size_t i = 0; i < count; ++i) {
        char path[512];
        const char *name = names[i];
        if (!name || !*name || strlen(name) > 100 || strchr(name, '/') || strchr(name, '\\'))
            return false;
        const char *from = entry_path(path, dir, name, sources ? sources[i] : NULL);
        long size = from ? entry_size(from) : -1;
        if (size < 0 || (uint64_t)size > UINT32_MAX) return false;
        sizes[i] = (uint32_t)size;
        total += sizes[i];
    }
    if (progress && !progress(0, total, NULL, context)) return false;
    FILE *out = fopen(dest, "wb");
    if (!out) return false;
    Item items[ZIP_MAX] = {{0}};
    bool ok = true;
    uint8_t fallback[8192];
    uint8_t *large = malloc(ZIP_CHUNK);
    uint8_t *buffer = large ? large : fallback;
    size_t chunk_size = large ? ZIP_CHUNK : sizeof(fallback);
    for (size_t i = 0; i < count && ok; ++i) {
        char path[512];
        size_t name_len = strlen(names[i]);
        if (progress && !progress(done, total, names[i], context)) { ok = false; break; }
        const char *from = entry_path(path, dir, names[i], sources ? sources[i] : NULL);
        FILE *in = from ? fopen(from, "rb") : NULL;
        if (!in) { ok = false; break; }
        long at = ftell(out);
        items[i] = (Item){.at = (uint32_t)at, .name = names[i]};
        ok = at >= 0 && w32(out, 0x04034b50) && w16(out, 20) && w16(out, 0) &&
             w16(out, 0) && w16(out, 0) && w16(out, 0) &&
             w32(out, 0) && w32(out, 0) && w32(out, 0) &&
             w16(out, (uint16_t)name_len) && w16(out, 0) &&
             fwrite(names[i], 1, name_len, out) == name_len;
        uint32_t crc = 0xffffffffu, length = 0;
        size_t n;
        while (ok && (n = fread(buffer, 1, chunk_size, in)) != 0) {
            if (length > UINT32_MAX - n || fwrite(buffer, 1, n, out) != n) { ok = false; break; }
            length += (uint32_t)n;
            crc = crc_next(crc, buffer, n);
            done += n;
            if (progress && !progress(done, total, names[i], context)) ok = false;
        }
        if (length != sizes[i]) ok = false;
        if (ferror(in)) ok = false;
        if (fclose(in) != 0) ok = false;
        long after = ftell(out);
        items[i].crc = crc ^ 0xffffffffu; items[i].size = length;
        if (ok) ok = after >= 0 && fseek(out, at + 14, SEEK_SET) == 0 &&
                     w32(out, items[i].crc) && w32(out, length) && w32(out, length) &&
                     fseek(out, after, SEEK_SET) == 0;
    }
    long central = ftell(out);
    for (size_t i = 0; i < count && ok; ++i) {
        size_t n = strlen(items[i].name);
        ok = w32(out, 0x02014b50) && w16(out, 20) && w16(out, 20) &&
             w16(out, 0) && w16(out, 0) && w16(out, 0) && w16(out, 0) &&
             w32(out, items[i].crc) && w32(out, items[i].size) && w32(out, items[i].size) &&
             w16(out, (uint16_t)n) && w16(out, 0) && w16(out, 0) &&
             w16(out, 0) && w16(out, 0) && w32(out, 0) && w32(out, items[i].at) &&
             fwrite(items[i].name, 1, n, out) == n;
    }
    long end = ftell(out);
    if (ok) ok = central >= 0 && end >= central && w32(out, 0x06054b50) &&
                 w16(out, 0) && w16(out, 0) && w16(out, count) && w16(out, count) &&
                 w32(out, (uint32_t)(end-central)) && w32(out, (uint32_t)central) && w16(out, 0);
    if (fflush(out) != 0) ok = false;
    if (fclose(out) != 0) ok = false;
    free(large);
    if (!ok) remove(dest);
    return ok;
}

bool zip_store_files(const char *dest, const char *dir, const char *const *names, size_t count) {
    return zip_store_progress(dest, dir, names, NULL, count, NULL, NULL);
}

bool zip_verify_progress(const char *path, const char *const *names, size_t count,
                         ZipProgress progress, void *context) {
    if (!path || !names || !count || count > ZIP_MAX) return false;
    init_crc();
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    long size = fseek(f, 0, SEEK_END) == 0 ? ftell(f) : -1;
    bool ok = size >= 22 && fseek(f, 0, SEEK_SET) == 0 &&
              (!progress || progress(0, (uint64_t)size, NULL, context));
    uint8_t h[30], fallback[8192];
    uint8_t *large = malloc(ZIP_CHUNK);
    uint8_t *buffer = large ? large : fallback;
    size_t chunk_size = large ? ZIP_CHUNK : sizeof(fallback);
    Item items[ZIP_MAX] = {{0}};
    for (size_t i = 0; i < count && ok; ++i) {
        long at = ftell(f);
        ok = fread(h, 1, sizeof(h), f) == sizeof(h) && r32(h) == 0x04034b50 &&
             r16(h+8) == 0 && r16(h+26) == strlen(names[i]) && r16(h+28) == 0;
        if (!ok) break;
        char name[101] = {0};
        uint32_t length = r32(h+18), remaining = length, crc = 0xffffffffu;
        if (r16(h+26) > 100 || fread(name, 1, r16(h+26), f) != r16(h+26) ||
            strcmp(name, names[i]) || length != r32(h+22)) { ok = false; break; }
        uint64_t offset = (uint64_t)at + sizeof(h) + r16(h+26);
        while (remaining && ok) {
            size_t chunk = remaining < chunk_size ? remaining : chunk_size;
            if (fread(buffer, 1, chunk, f) != chunk) { ok = false; break; }
            crc = crc_next(crc, buffer, chunk); remaining -= chunk;
            if (progress && !progress(offset+length-remaining, (uint64_t)size, names[i], context))
                ok = false;
        }
        if ((crc ^ 0xffffffffu) != r32(h+14)) ok = false;
        items[i] = (Item){.crc = r32(h+14), .size = length, .at = (uint32_t)at,
                          .name = names[i]};
    }
    if (ok) {
        long central = ftell(f);
        for (size_t i = 0; i < count && ok; ++i) {
            uint8_t c[46];
            ok = fread(c, 1, sizeof(c), f) == sizeof(c) && r32(c) == 0x02014b50 &&
                 r32(c+16) == items[i].crc && r32(c+20) == items[i].size &&
                 r32(c+24) == items[i].size && r32(c+42) == items[i].at &&
                 r16(c+28) == strlen(names[i]) && !r16(c+30) && !r16(c+32);
            if (ok) {
                char name[101] = {0};
                ok = r16(c+28) <= 100 && fread(name, 1, r16(c+28), f) == r16(c+28) &&
                     strcmp(name, names[i]) == 0;
            }
        }
        uint8_t e[22];
        if (ok) ok = fread(e, 1, sizeof(e), f) == sizeof(e) && r32(e) == 0x06054b50 &&
                     r16(e+10) == count && r32(e+16) == (uint32_t)central &&
                     r32(e+12) == (uint32_t)(ftell(f) - 22 - central);
    }
    if (fclose(f) != 0) ok = false;
    free(large);
    return ok;
}

bool zip_verify(const char *path, const char *const *names, size_t count) {
    return zip_verify_progress(path, names, count, NULL, NULL);
}
