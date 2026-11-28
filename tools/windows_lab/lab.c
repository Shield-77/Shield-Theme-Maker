#include "audio_convert.h"
#include "bcstm_validate.h"
#include "image_crop.h"
#include "splash_export.h"
#include "stb_image.h"
#include "stbi_image_write.h"
#include "theme_body.h"
#include "zip_store.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <psapi.h>

static SampleMap map;
extern int shield_lab_png_allocation_limit;

typedef struct { FILE *out; uint32_t remaining; bool write_failed; } PreviewCapture;

static bool capture_preview(const int16_t *samples, size_t frames, void *context) {
    PreviewCapture *capture = context;
    if (frames > capture->remaining) frames = capture->remaining;
    if (fwrite(samples, 4, frames, capture->out) != frames) {
        capture->write_failed = true;
        return false;
    }
    capture->remaining -= (uint32_t)frames;
    return capture->remaining != 0;
}

static bool archive_limit(uint64_t done, uint64_t total, const char *name, void *context) {
    (void)total; (void)name;
    uint64_t limit = *(const uint64_t *)context;
    return !limit || done < limit;
}

static bool check_crop_controls(void) {
    ImageCrop crop = {CROP_EXTEND, 100, 50, 50};
    ImageCropView last = image_crop_view(1600, 576, 400, 240, crop);
    for (int zoom = 95; zoom >= CROP_EXTEND_MIN; zoom -= 5) {
        if (!image_crop_zoom(&crop, 1600, 576, 400, 240, -1) ||
            crop.mode != CROP_EXTEND || crop.zoom != zoom) return false;
        ImageCropView next = image_crop_view(1600, 576, 400, 240, crop);
        if (next.width <= last.width || next.height <= last.height ||
            next.x*2 + next.width != (1600LL << 16)) return false;
        last = next;
    }
    if (image_crop_zoom(&crop, 1600, 576, 400, 240, -1)) return false;
    for (int zoom = CROP_EXTEND_MIN+5; zoom <= CROP_MAX_ZOOM; zoom += 5) {
        if (!image_crop_zoom(&crop, 1600, 576, 400, 240, 1) ||
            crop.mode != CROP_EXTEND || crop.zoom != zoom) return false;
        ImageCropView next = image_crop_view(1600, 576, 400, 240, crop);
        if (next.width >= last.width || next.height >= last.height) return false;
        last = next;
    }
    if (image_crop_zoom(&crop, 1600, 576, 400, 240, 1) ||
        !image_crop_place(&crop, 1600, 576, 400, 240, 100, 100) ||
        crop.x != 100 || crop.y != 100 ||
        !image_crop_pan(&crop, 1600, 576, 400, 240, -16, -16)) return false;
    ImageCrop whole = {CROP_WHOLE, 100, 50, 50};
    if (image_crop_pan(&whole, 1600, 576, 400, 240, 16, 16) ||
        image_crop_zoom(&whole, 1600, 576, 400, 240, 1)) return false;
    return true;
}

static uint8_t *load(const char *path, int *w, int *h) {
    if (!stbi_info(path, w, h, NULL) || *w < 1 || *h < 1 || *w > 4096 || *h > 4096 ||
        (int64_t)*w * *h > 2400000) return NULL;
    return stbi_load(path, w, h, NULL, 4);
}

static bool joined(char path[1024], const char *dir, const char *file) {
    int n = snprintf(path, 1024, "%s/%s", dir, file);
    return n >= 0 && n < 1024;
}

static bool crop_file(char **arg) {
    int width = atoi(arg[3]), height = atoi(arg[4]);
    ImageCrop crop = {atoi(arg[5]), atoi(arg[6]), atoi(arg[7]), atoi(arg[8])};
    if (width < 1 || width > 512 || height < 1 || height > 256 ||
        crop.mode < 0 || crop.mode > 2 || crop.zoom < 1 || crop.zoom > 250 ||
        crop.x < 0 || crop.x > 100 || crop.y < 0 || crop.y > 100)
        return false;
    int sw, sh;
    uint8_t *image = load(arg[1], &sw, &sh);
    if (!image) return false;
    if (strcmp(arg[9], "manual") != 0)
        image_crop_focus(image, sw, sh, width, height, &crop, strcmp(arg[9], "legacy") == 0);
    uint8_t *out = malloc((size_t)width*height*3);
    if (out) image_crop_rgb(out, width*3, width, height, image, sw, sh, crop, &map);
    bool ok = out && stbi_write_png(arg[2], width, height, 3, out, width*3);
    if (ok) printf("focus=%d,%d\n", crop.x, crop.y);
    free(out); stbi_image_free(image);
    return ok;
}

static bool package_splash(char **arg) {
    uint8_t *preview = malloc(400*480*3);
    bool ok = preview != NULL;
    char path[1024];
    for (int i = 0; i < 2 && ok; ++i) {
        int w, h;
        uint8_t *pixels = load(arg[i+1], &w, &h);
        ImageCrop crop = {0, 100, 50, 50};
        if (pixels) image_crop_focus(pixels, w, h, i ? 320 : 400, 240, &crop, false);
        ok = pixels && joined(path, arg[3], splash_names[i]) &&
             splash_write_screen(path, preview, i, pixels, w, h, crop, &map);
        stbi_image_free(pixels);
    }
    if (ok) ok = joined(path, arg[3], splash_names[2]) &&
                 stbi_write_png(path, 400, 480, 3, preview, 400*3) &&
                 splash_write_metadata(arg[3], "Lab test", preview) &&
                 splash_files_valid(arg[3], true) &&
                 zip_store_files(arg[4], arg[3], splash_names, 5) &&
                 zip_verify(arg[4], splash_names, 5);
    free(preview);
    return ok;
}

static bool create_body(char **arg) {
    uint8_t *data = calloc(1, THEME_BODY_SIZE);
    if (!data) return false;
    theme_body_header(data, atoi(arg[4]) != 0);
    bool ok = true;
    for (int i = 0; i < 2 && ok; ++i) {
        int w, h;
        uint8_t *pixels = load(arg[i+1], &w, &h);
        ok = pixels != NULL;
        if (ok)
            theme_body_texture(data + THEME_BODY_HEADER + i*THEME_TEX_BYTES, pixels, w, h,
                               i ? 320 : 412, (ImageCrop){0,100,50,50}, &map, NULL);
        stbi_image_free(pixels);
    }
    FILE *f = ok ? fopen(arg[3], "wb") : NULL;
    ok = f && theme_body_write(f, data, NULL);
    if (f && fclose(f) != 0) ok = false;
    free(data);
    return ok && theme_body_valid(arg[3]);
}

static bool count_cancel(void *context) {
    unsigned *remaining = context;
    if (*remaining) --*remaining;
    return !*remaining;
}

static bool run(int argc, char **arg) {
    if (argc == 1 && strcmp(arg[0], "crop-controls") == 0)
        return check_crop_controls();
    if (argc == 6 && strcmp(arg[0], "zip-direct") == 0) {
        const char *names[] = {arg[3]};
        const char *paths[] = {arg[4]};
        uint64_t limit = strtoull(arg[5], NULL, 10);
        return zip_store_progress(arg[1], arg[2], names, paths, 1, archive_limit, &limit) &&
               zip_verify(arg[1], names, 1);
    }
    if (argc == 8 && strcmp(arg[0], "stream-preview") == 0) {
        FILE *out = fopen(arg[2], "wb");
        if (!out) return false;
        PreviewCapture capture = {out, strtoul(arg[7], NULL, 10), false};
        bool cancelled = false;
        bool played = audio_lab_preview(arg[1], strtoul(arg[3], NULL, 10),
                                       strtoul(arg[4], NULL, 10), strtoul(arg[5], NULL, 10),
                                       atoi(arg[6]) != 0, capture_preview, &capture, &cancelled);
        bool closed = fclose(out) == 0;
        printf("played=%d cancelled=%d\n", played, cancelled);
        return (played || cancelled) && closed && !capture.write_failed;
    }
    if (argc == 3 && strcmp(arg[0], "png-oom") == 0) {
        uint8_t pixels[64*64*3] = {0};
        shield_lab_png_allocation_limit = atoi(arg[2]);
        if (stbi_write_png(arg[1], 64, 64, 3, pixels, 64*3)) return false;
        shield_lab_png_allocation_limit = -1;
        return stbi_write_png(arg[1], 64, 64, 3, pixels, 64*3);
    }
    if (argc == 10 && strcmp(arg[0], "crop") == 0) return crop_file(arg);
    if (argc == 5 && strcmp(arg[0], "splash") == 0) return package_splash(arg);
    if (argc == 5 && strcmp(arg[0], "body") == 0) return create_body(arg);
    if (argc > 3 && strcmp(arg[0], "zip") == 0)
        return zip_store_files(arg[1], arg[2], (const char *const *)(arg+3), argc-3);
    if (argc > 2 && strcmp(arg[0], "zip-verify") == 0)
        return zip_verify(arg[1], (const char *const *)(arg+2), argc-2);
    if (argc == 2 && strcmp(arg[0], "probe") == 0) {
        AudioInfo info;
        if (!audio_probe(arg[1], &info)) {
            printf("read_error=%u\n", (unsigned)info.error);
            return false;
        }
        printf("duration_ms=%u approximate=%d\n", (unsigned)info.duration_ms, info.approximate);
        return true;
    }
    if (argc == 2 && strcmp(arg[0], "bcstm") == 0) {
        BcstmInfo info;
        if (!bcstm_validate(arg[1], &info)) return false;
        printf("rate=%u channels=%u frames=%u loop=%u bytes=%u encoding=%u\n",
               (unsigned)info.sample_rate, info.channels, (unsigned)info.loop_end,
               (unsigned)info.loop_start, (unsigned)info.file_size, info.encoding);
        return true;
    }
    if ((argc >= 9 && argc <= 11) && strcmp(arg[0], "convert") == 0) {
        unsigned speed = argc >= 10 ? (unsigned)atoi(arg[9]) : AUDIO_SPEED_NORMAL;
        unsigned remaining = argc == 11 ? (unsigned)atoi(arg[10]) : 0;
        return audio_lab_convert(arg[1], arg[2], strtoul(arg[3], NULL, 10),
                                 strtoul(arg[4], NULL, 10), strtoul(arg[5], NULL, 10),
                                 atoi(arg[6]) != 0, atoi(arg[7]), speed, atoi(arg[8]) != 0,
                                 remaining ? count_cancel : NULL, &remaining);
    }
    if (argc == 1 && strcmp(arg[0], "limits") == 0) {
        for (unsigned i = 0; i < AUDIO_QUALITY_COUNT; ++i) {
            AudioProfile p = audio_profile(i);
            unsigned frames = (uint64_t)p.max_ms*p.rate/1000;
            unsigned next = (uint64_t)(p.max_ms+1)*p.rate/1000;
            if (audio_bcstm_size(frames) > SHIELD_BCSTM_LIMIT ||
                audio_bcstm_size(next) <= SHIELD_BCSTM_LIMIT) return false;
            printf("rate=%u max_ms=%u bytes=%u\n", (unsigned)p.rate,
                   (unsigned)p.max_ms, (unsigned)audio_bcstm_size(frames));
        }
        return true;
    }
    fprintf(stderr, "Commands: crop, splash, body, zip, zip-verify, probe, bcstm, convert, limits\n");
    return false;
}

int main(int argc, char **argv) {
    LARGE_INTEGER start, end, frequency;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&start);
    bool ok = run(argc-1, argv+1);
    QueryPerformanceCounter(&end);
    PROCESS_MEMORY_COUNTERS memory = {0};
    GetProcessMemoryInfo(GetCurrentProcess(), &memory, sizeof(memory));
    printf("time_ms=%.3f peak_kib=%zu\n", (end.QuadPart-start.QuadPart)*1000.0/frequency.QuadPart,
           (size_t)memory.PeakWorkingSetSize/1024);
    return ok ? 0 : 1;
}
