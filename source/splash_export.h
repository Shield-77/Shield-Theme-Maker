#ifndef SHIELD_SPLASH_EXPORT_H
#define SHIELD_SPLASH_EXPORT_H

#include "image_crop.h"

extern const char *const splash_names[5];

/* Renders one screen into its section of a 400x480 RGB preview, then writes
   the same pixels in the column-major BGR888 layout read by Luma. */
bool splash_write_screen(const char *path, uint8_t *preview, int screen,
                         const uint8_t *rgba, int sw, int sh,
                         ImageCrop crop, SampleMap *map);
bool splash_files_valid(const char *directory, bool metadata);
bool splash_write_metadata(const char *directory, const char *title, const uint8_t *preview);
bool splash_encode_bgr(const uint8_t *rgb, int stride, int width, int height,
                       uint8_t *framebuffer);

#endif
