#include "theme_body.h"

static void put32(uint8_t *p, uint32_t v) {
    for (unsigned i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (i*8));
}

void theme_body_header(uint8_t *body, bool music) {
    put32(body, 1);
    body[5] = music;
    put32(body + 0x0c, 3); put32(body + 0x10, 1); put32(body + 0x18, THEME_BODY_HEADER);
    put32(body + 0x20, 3); put32(body + 0x24, 1);
    put32(body + 0x28, THEME_BODY_HEADER + THEME_TEX_BYTES);
}

static void put_pixel(uint8_t *dest, unsigned x, unsigned y, unsigned rgb) {
    unsigned tile = (((y >> 3)*(THEME_TEX_W >> 3) + (x >> 3)) << 6) +
        ((x & 1) | ((y & 1) << 1) | ((x & 2) << 1) | ((y & 2) << 2) |
         ((x & 4) << 2) | ((y & 4) << 3));
    dest[2*tile] = (uint8_t)rgb;
    dest[2*tile+1] = (uint8_t)(rgb >> 8);
}

void theme_body_texture(uint8_t *dest, const uint8_t *rgba, int sw, int sh, int width,
                        ImageCrop crop, SampleMap *map, void (*progress)(unsigned)) {
    int visible_width = width == 412 ? 400 : width;
    image_crop_map(map, sw, sh, visible_width, 240, width, 240, crop, false);
    uint16_t row[THEME_TEX_W];
    for (unsigned y = 0; y < THEME_TEX_H; ++y) {
        if (y < 240) {
            int x = 0;
            for (; x < width; ++x) {
                int r, g, b;
                image_crop_sample(rgba, sw, map, x, y, &r, &g, &b);
                row[x] = (uint16_t)(((r & 0xf8) << 8) | ((g & 0xfc) << 3) | (b >> 3));
            }
            for (; x < THEME_TEX_W; ++x) row[x] = row[width-1];
        }
        for (unsigned x = 0; x < THEME_TEX_W; ++x) put_pixel(dest, x, y, row[x]);
        if (progress && (y & 31) == 31) progress(y+1);
    }
}

bool theme_body_write(FILE *out, const uint8_t *body, void (*progress)(unsigned)) {
    uint8_t header[4] = {0x11, THEME_BODY_SIZE & 255,
                         (THEME_BODY_SIZE >> 8) & 255, (THEME_BODY_SIZE >> 16) & 255};
    if (fwrite(header, 1, sizeof(header), out) != sizeof(header)) return false;
    uint8_t packed[9*128];
    for (size_t at = 0; at < THEME_BODY_SIZE;) {
        size_t used = 0;
        while (used < sizeof(packed) && at < THEME_BODY_SIZE) {
            packed[used++] = 0;
            for (int i = 0; i < 8 && at < THEME_BODY_SIZE; ++i)
                packed[used++] = body[at++];
        }
        if (fwrite(packed, 1, used, out) != used) return false;
        if (progress && !(at & 0xffff)) progress((unsigned)at);
    }
    return true;
}

bool theme_body_valid(const char *path) {
    FILE *in = fopen(path, "rb");
    if (!in) return false;
    uint8_t header[4];
    bool ok = fread(header, 1, sizeof(header), in) == sizeof(header) &&
              header[0] == 0x11 && header[1] == (THEME_BODY_SIZE & 255) &&
              header[2] == ((THEME_BODY_SIZE >> 8) & 255) && header[3] == (THEME_BODY_SIZE >> 16) &&
              fseek(in, 0, SEEK_END) == 0 &&
              ftell(in) == 4 + THEME_BODY_SIZE + (THEME_BODY_SIZE+7)/8;
    fclose(in);
    return ok;
}
