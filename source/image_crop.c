#include "image_crop.h"
#include <stddef.h>
#include <stdlib.h>

static int clamp_focus(int n) { return n < 0 ? 0 : n > 100 ? 100 : n; }

static int64_t crop_scale(int sw, int sh, int dw, int dh, ImageCrop crop) {
    int64_t sx = (int64_t)sw << 16, sy = (int64_t)sh << 16;
    if (crop.mode == CROP_FILL) {
        /* Round down so a filled image never exposes a subpixel of a border. */
        sx /= dw; sy /= dh;
        return (sx < sy ? sx : sy)*100/(crop.zoom < 100 ? 100 : crop.zoom);
    }
    /* Round up so the complete image fits at the default zoom. */
    sx = (sx+dw-1)/dw; sy = (sy+dh-1)/dh;
    int zoom = crop.mode == CROP_WHOLE ? CROP_BASE_ZOOM : crop.zoom;
    if (zoom < CROP_EXTEND_MIN) zoom = CROP_EXTEND_MIN;
    return (sx > sy ? sx : sy)*100/zoom;
}

static int64_t axis_origin(int length, int64_t span, int focus) {
    int64_t travel = ((int64_t)length << 16) - span;
    return travel > 0 ? travel*clamp_focus(focus)/100 : travel/2;
}

ImageCropView image_crop_view(int sw, int sh, int dw, int dh, ImageCrop crop) {
    if (sw < 1 || sh < 1 || dw < 1 || dh < 1) return (ImageCropView){0};
    int64_t scale = crop_scale(sw, sh, dw, dh, crop);
    int64_t width = dw*scale, height = dh*scale;
    return (ImageCropView){axis_origin(sw, width, crop.x), axis_origin(sh, height, crop.y),
                           width, height, width < ((int64_t)sw << 16),
                           height < ((int64_t)sh << 16)};
}

static int focus_for_center(int length, int64_t span, int64_t center) {
    int64_t travel = ((int64_t)length << 16) - span;
    if (travel <= 0) return 50;
    int64_t origin = center - span/2;
    if (origin <= 0) return 0;
    if (origin >= travel) return 100;
    return (int)((origin*100 + travel/2)/travel);
}

static bool position_crop(ImageCrop *crop, int sw, int sh, ImageCropView view,
                          int64_t x, int64_t y) {
    int next_x = focus_for_center(sw, view.width, x);
    int next_y = focus_for_center(sh, view.height, y);
    bool changed = crop->x != next_x || crop->y != next_y;
    crop->x = next_x;
    crop->y = next_y;
    return changed;
}

bool image_crop_zoom(ImageCrop *crop, int sw, int sh, int dw, int dh, int direction) {
    if (!direction || crop->mode == CROP_WHOLE) return false;
    int minimum = crop->mode == CROP_EXTEND ? CROP_EXTEND_MIN : CROP_BASE_ZOOM;
    int zoom = crop->zoom + (direction > 0 ? 5 : -5);
    if (zoom < minimum) zoom = minimum;
    if (zoom > CROP_MAX_ZOOM) zoom = CROP_MAX_ZOOM;
    if (zoom == crop->zoom) return false;
    ImageCropView prior = image_crop_view(sw, sh, dw, dh, *crop);
    crop->zoom = zoom;
    ImageCropView next = image_crop_view(sw, sh, dw, dh, *crop);
    position_crop(crop, sw, sh, next, prior.x+prior.width/2, prior.y+prior.height/2);
    return true;
}

bool image_crop_pan(ImageCrop *crop, int sw, int sh, int dw, int dh, int dx, int dy) {
    ImageCropView view = image_crop_view(sw, sh, dw, dh, *crop);
    if ((!dx || !view.pan_x) && (!dy || !view.pan_y)) return false;
    int old_x = crop->x, old_y = crop->y;
    position_crop(crop, sw, sh, view,
                  view.x+view.width/2+(int64_t)dx*view.width/dw,
                  view.y+view.height/2+(int64_t)dy*view.height/dh);
    if (dx && view.pan_x && crop->x == old_x) crop->x = clamp_focus(old_x+(dx > 0 ? 1 : -1));
    if (dy && view.pan_y && crop->y == old_y) crop->y = clamp_focus(old_y+(dy > 0 ? 1 : -1));
    return crop->x != old_x || crop->y != old_y;
}

bool image_crop_place(ImageCrop *crop, int sw, int sh, int dw, int dh, int x, int y) {
    ImageCropView view = image_crop_view(sw, sh, dw, dh, *crop);
    if (!view.pan_x && !view.pan_y) return false;
    return position_crop(crop, sw, sh, view, ((int64_t)sw << 16)*clamp_focus(x)/100,
                         ((int64_t)sh << 16)*clamp_focus(y)/100);
}

/* Lightweight detail centroid: no model, network, or extra image decode. */
void image_crop_focus(const uint8_t *src, int sw, int sh, int dw, int dh, ImageCrop *crop, bool legacy) {
    enum { GRID_X = 24, GRID_Y = 18 };
    int lum[GRID_Y][GRID_X], sat[GRID_Y][GRID_X], alpha[GRID_Y][GRID_X];
    for (int y = 0; y < GRID_Y; ++y) for (int x = 0; x < GRID_X; ++x) {
        int px = (2*x+1)*sw/(2*GRID_X), py = (2*y+1)*sh/(2*GRID_Y);
        const uint8_t *p = src + ((size_t)py*sw + px)*4;
        int hi = p[0] > p[1] ? p[0] : p[1];
        int lo = p[0] < p[1] ? p[0] : p[1];
        if (p[2] > hi) hi = p[2];
        if (p[2] < lo) lo = p[2];
        lum[y][x] = (p[0]*3 + p[1]*6 + p[2])/10;
        sat[y][x] = hi - lo;
        alpha[y][x] = p[3];
        if (!legacy) lum[y][x] = (lum[y][x]*p[3] + 12*(255-p[3]))/255;
    }
    uint64_t weight_sum = 0, x_sum = 0, y_sum = 0;
    for (int y = 1; y < GRID_Y-1; ++y) for (int x = 1; x < GRID_X-1; ++x) {
        int dx = abs(lum[y][x+1] - lum[y][x-1]);
        int dy = abs(lum[y+1][x] - lum[y-1][x]);
        int center = 80 - abs(2*x+1-GRID_X) - abs(2*y+1-GRID_Y);
        uint32_t weight;
        if (legacy) weight = (32 + dx + dy + sat[y][x]/3) * center;
        else {
            /* Local contrast beats a global saturation bias. Keep a small
               center preference and discount transparent or very dark cells. */
            int detail = dx + dy;
            int contrast = abs(lum[y][x] - (lum[y-1][x]+lum[y+1][x]+lum[y][x-1]+lum[y][x+1])/4);
            int evidence = detail + contrast*2 + sat[y][x]/4;
            if (lum[y][x] < 24) evidence = evidence*3/4;
            weight = (uint32_t)((evidence*evidence + 64) * (unsigned)center / 32) * alpha[y][x] / 255;
        }
        weight_sum += weight;
        x_sum += (uint64_t)(2*x+1) * weight;
        y_sum += (uint64_t)(2*y+1) * weight;
    }
    int target_x = weight_sum ? (int)(x_sum * sw / (2*GRID_X*weight_sum)) : sw/2;
    int target_y = weight_sum ? (int)(y_sum * sh / (2*GRID_Y*weight_sum)) : sh/2;
    ImageCropView view = image_crop_view(sw, sh, dw, dh, *crop);
    position_crop(crop, sw, sh, view, (int64_t)target_x << 16, (int64_t)target_y << 16);
}

static int clamp_pixel(int pixel, int length) {
    return pixel < 0 ? 0 : pixel >= length ? length - 1 : pixel;
}

static void build_axis(AxisSample *axis, int length, int source_length, int display_length,
                       int64_t scale, int64_t origin, bool contain, bool quick) {
    int64_t source = (int64_t)source_length << 16;
    /* HOME top textures have six extra pixels on each side. */
    origin -= (int64_t)(length-display_length)*scale/2;
    for (int i = 0; i < length; ++i) {
        int64_t center = origin + ((int64_t)(2 * i + 1) * scale) / 2;
        if (contain && (center < 0 || center >= source)) {
            axis[i] = (AxisSample){.index = {-1}, .count = 0};
        } else if (scale >= (2LL << 16)) {
            // The screen preview uses four samples per pixel; exports use sixteen.
            axis[i].count = quick ? 2 : 4;
            for (unsigned j = 0; j < axis[i].count; ++j) {
                int offset = quick ? (2 * (int)j - 1) : (2 * (int)j - 3);
                axis[i].index[j] = clamp_pixel((int)((center + offset * scale / (quick ? 4 : 8)) >> 16), source_length);
                axis[i].weight[j] = quick ? 128 : 64;
            }
        } else {
            // Bilinear interpolation when the scale is small or the image grows.
            int64_t pixel_center = center - (1LL << 15);
            int first = (int)(pixel_center >> 16);
            unsigned blend = (unsigned)((pixel_center & 0xffff) >> 8);
            axis[i] = (AxisSample){.index = {clamp_pixel(first, source_length),
                                             clamp_pixel(first + 1, source_length)},
                                    .weight = {256 - blend, blend}, .count = 2};
        }
    }
}

void image_crop_map(SampleMap *map, int sw, int sh, int dw, int dh,
                             int width, int height, ImageCrop crop, bool quick) {
    ImageCropView view = image_crop_view(sw, sh, dw, dh, crop);
    int64_t scale = view.width/dw;
    bool contain = crop.mode == CROP_WHOLE;
    build_axis(map->x, width, sw, dw, scale, view.x, contain, quick);
    build_axis(map->y, height, sh, dh, scale, view.y, contain, quick);
}

static inline int composited_channel(const uint8_t *pixel, int channel, int background) {
    return pixel[3] == 255 ? pixel[channel] :
        (pixel[channel] * pixel[3] + background * (255 - pixel[3])) / 255;
}

void image_crop_sample(const uint8_t *src, int sw, const SampleMap *map, int x, int y, int *r, int *g, int *b) {
    const AxisSample *ax = &map->x[x], *ay = &map->y[y];
    if (!ax->count || !ay->count) { *r = 6; *g = 11; *b = 39; return; }
    unsigned sum[3] = {0, 0, 0};
    for (unsigned j = 0; j < ay->count; ++j)
        for (unsigned i = 0; i < ax->count; ++i) {
            const uint8_t *pixel = src + ((size_t)ay->index[j] * sw + ax->index[i]) * 4;
            unsigned weight = ay->weight[j] * ax->weight[i];
            sum[0] += composited_channel(pixel, 0, 6) * weight;
            sum[1] += composited_channel(pixel, 1, 11) * weight;
            sum[2] += composited_channel(pixel, 2, 39) * weight;
        }
    *r = (sum[0] + 32768) >> 16;
    *g = (sum[1] + 32768) >> 16;
    *b = (sum[2] + 32768) >> 16;
}

void image_crop_rgb(uint8_t *rgb, int stride, int dw, int dh,
                    const uint8_t *rgba, int sw, int sh, ImageCrop crop, SampleMap *map) {
    image_crop_map(map, sw, sh, dw, dh, dw, dh, crop, false);
    for (int y = 0; y < dh; ++y) for (int x = 0; x < dw; ++x) {
        int r, g, b;
        image_crop_sample(rgba, sw, map, x, y, &r, &g, &b);
        uint8_t *p = rgb + (size_t)y*stride + x*3;
        p[0] = r; p[1] = g; p[2] = b;
    }
}
