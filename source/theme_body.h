#ifndef SHIELD_THEME_BODY_H
#define SHIELD_THEME_BODY_H

#include "image_crop.h"
#include <stdio.h>

enum {
    THEME_TEX_W = 512, THEME_TEX_H = 256,
    THEME_TEX_BYTES = THEME_TEX_W * THEME_TEX_H * 2,
    THEME_BODY_HEADER = 0x200,
    THEME_BODY_SIZE = THEME_BODY_HEADER + 2 * THEME_TEX_BYTES
};

void theme_body_header(uint8_t *body, bool music);
void theme_body_texture(uint8_t *dest, const uint8_t *rgba, int sw, int sh, int width,
                        ImageCrop crop, SampleMap *map, void (*progress)(unsigned));
bool theme_body_write(FILE *out, const uint8_t *body, void (*progress)(unsigned));
bool theme_body_valid(const char *path);

#endif
