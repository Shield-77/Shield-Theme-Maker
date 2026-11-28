#ifndef SHIELD_IMAGE_CROP_H
#define SHIELD_IMAGE_CROP_H

#include <stdbool.h>
#include <stdint.h>

typedef struct { int mode, zoom, x, y; } ImageCrop;
enum { CROP_FILL, CROP_WHOLE, CROP_EXTEND, CROP_MODE_COUNT };
enum { CROP_BASE_ZOOM = 100, CROP_EXTEND_MIN = 25, CROP_MAX_ZOOM = 250 };
/* Source coordinates in 16.16 fixed point. */
typedef struct {
    int64_t x, y, width, height;
    bool pan_x, pan_y;
} ImageCropView;
typedef struct { int index[4]; unsigned weight[4], count; } AxisSample;
typedef struct { AxisSample x[512], y[256]; } SampleMap;

void image_crop_focus(const uint8_t *rgba, int width, int height,
                      int display_width, int display_height, ImageCrop *crop, bool legacy);
ImageCropView image_crop_view(int sw, int sh, int dw, int dh, ImageCrop crop);
bool image_crop_zoom(ImageCrop *crop, int sw, int sh, int dw, int dh, int direction);
bool image_crop_pan(ImageCrop *crop, int sw, int sh, int dw, int dh, int dx, int dy);
bool image_crop_place(ImageCrop *crop, int sw, int sh, int dw, int dh, int x, int y);
void image_crop_map(SampleMap *map, int sw, int sh, int dw, int dh,
                    int width, int height, ImageCrop crop, bool quick);
void image_crop_sample(const uint8_t *rgba, int sw, const SampleMap *map,
                       int x, int y, int *r, int *g, int *b);
void image_crop_rgb(uint8_t *rgb, int stride, int dw, int dh,
                    const uint8_t *rgba, int sw, int sh, ImageCrop crop, SampleMap *map);

#endif
