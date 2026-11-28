#include "splash_export.h"
#include "stb_image.h"
#include "stbi_image_write.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *const splash_names[5] = {
    "splash.bin", "splashbottom.bin", "preview.png", "icon.png", "info.smdh"
};

static void splash_text(uint8_t *out, size_t chars, const char *text) {
    for (size_t i = 0; i + 1 < chars && text[i]; ++i) out[i*2] = (uint8_t)text[i];
}

bool splash_write_metadata(const char *directory, const char *title, const uint8_t *preview) {
    char path[512];
    uint8_t *data = calloc(1, 0x36c0);
    uint8_t *icon = malloc(48*48*3);
    if (!data || !icon) { free(data); free(icon); return false; }
    memcpy(data, "SMDH", 4);
    for (unsigned i = 0; i < 12; ++i) {
        uint8_t *language = data + 8 + i*0x200;
        splash_text(language, 0x40, title);
        splash_text(language + 0x80, 0x80, "Made with SHIELD Theme Maker");
        splash_text(language + 0x180, 0x40, "Shield-77");
    }
    for (int n = 24; n <= 48; n *= 2) {
        uint8_t *dst = data + (n == 24 ? 0x2040 : 0x24c0);
        for (int y = 0; y < n; ++y) for (int x = 0; x < n; ++x) {
            const uint8_t *p = preview + (((2*y+1)*120/n)*400 + 80 + (2*x+1)*120/n)*3;
            if (n == 48) memcpy(icon + (y*n+x)*3, p, 3);
            unsigned tile = (((y >> 3)*(n >> 3) + (x >> 3)) << 6) +
                ((x & 1) | ((y & 1) << 1) | ((x & 2) << 1) |
                 ((y & 2) << 2) | ((x & 4) << 2) | ((y & 4) << 3));
            unsigned rgb = ((p[0] & 0xf8) << 8) | ((p[1] & 0xfc) << 3) | (p[2] >> 3);
            dst[tile*2] = (uint8_t)rgb;
            dst[tile*2+1] = (uint8_t)(rgb >> 8);
        }
    }
    bool ok = snprintf(path, sizeof(path), "%s/%s", directory, splash_names[3]) < (int)sizeof(path) &&
              stbi_write_png(path, 48, 48, 3, icon, 48*3);
    if (snprintf(path, sizeof(path), "%s/%s", directory, splash_names[4]) >= (int)sizeof(path))
        ok = false;
    FILE *f = ok ? fopen(path, "wb") : NULL;
    ok = f && fwrite(data, 1, 0x36c0, f) == 0x36c0;
    if (f && fclose(f) != 0) ok = false;
    free(data); free(icon);
    return ok;
}

bool splash_encode_bgr(const uint8_t *rgb, int stride, int width, int height,
                       uint8_t *framebuffer) {
    if (!rgb || !framebuffer || (width != 320 && width != 400) ||
        height != 240 || stride < width*3) return false;
    for (int x = 0; x < width; ++x) for (int y = 0; y < height; ++y) {
        const uint8_t *p = rgb + y*stride + x*3;
        uint8_t *dest = framebuffer + (x*height + height - 1 - y)*3;
        dest[0] = p[2]; dest[1] = p[1]; dest[2] = p[0];
    }
    return true;
}

bool splash_write_screen(const char *path, uint8_t *preview, int screen,
                         const uint8_t *rgba, int sw, int sh,
                         ImageCrop crop, SampleMap *map) {
    if (!path || !preview || !rgba || !map || sw < 1 || sh < 1 ||
        (screen != 0 && screen != 1)) return false;
    int width = screen ? 320 : 400;
    uint8_t *area = preview + screen*400*240*3;
    if (screen) memset(area, 0, 400*240*3);
    uint8_t *image = area + (400-width)/2*3;
    image_crop_rgb(image, 400*3, width, 240, rgba, sw, sh, crop, map);
    size_t size = (size_t)width*240*3;
    uint8_t *data = malloc(size);
    if (!data) return false;
    bool ok = splash_encode_bgr(image, 400*3, width, 240, data);
    FILE *f = ok ? fopen(path, "wb") : NULL;
    ok = f && fwrite(data, 1, size, f) == size;
    if (f && fclose(f) != 0) ok = false;
    free(data);
    if (!ok && f) remove(path);
    return ok;
}

bool splash_files_valid(const char *directory, bool metadata) {
    char path[512];
    for (unsigned i = 0; i < (metadata ? 5u : 3u); ++i) {
        if (snprintf(path, sizeof(path), "%s/%s", directory, splash_names[i]) >= (int)sizeof(path))
            return false;
        if (i == 2 || i == 3) {
            int w, h, c;
            if (!stbi_info(path, &w, &h, &c) || w != (i == 2 ? 400 : 48) ||
                h != (i == 2 ? 480 : 48)) return false;
            continue;
        }
        FILE *f = fopen(path, "rb");
        if (!f) return false;
        char magic[4];
        bool ok = i < 2 || (fread(magic, 1, sizeof(magic), f) == sizeof(magic) &&
                            memcmp(magic, "SMDH", sizeof(magic)) == 0);
        long size = i == 0 ? 288000 : i == 1 ? 230400 : 0x36c0;
        ok = ok && fseek(f, 0, SEEK_END) == 0 && ftell(f) == size;
        fclose(f);
        if (!ok) return false;
    }
    return true;
}
