#include <3ds.h>
#include <dirent.h>
#include <sys/stat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <stdint.h>
#include <stdatomic.h>
#include <unistd.h>
#include <3ds/util/utf.h>
#include <3ds/archive.h>

#include "stb_image.h"
#include "image_crop.h"
#include "splash_export.h"
#include "theme_body.h"
#include "stbi_image_write.h"
#include "audio_convert.h"
#include "bcstm_validate.h"
#include "zip_store.h"
#include "ui.h"
#include "locale.h"

#define MAX_ENTRIES 512
#define PATH_SIZE 512
#define LANGUAGE_PATH "sdmc:/3ds/ShieldThemeMaker/ui-language.dat"
#define GUIDE_PATH "sdmc:/3ds/ShieldThemeMaker/guide-seen.dat"
#define GUIDE_VERSION '3'
#define GUIDE_PAGES 12
#define MODE_CHOICE -1

typedef struct { char name[256]; u64 modified; bool directory, dated; } Entry;
static Entry entries[MAX_ENTRIES];
static int count, cursor, scroll, phase, edit_target;
static int crop_mode[2];
static ImageCrop crops[2][CROP_MODE_COUNT];
static bool focus_ready[2][CROP_MODE_COUNT], crop_touch;
static stbi_uc *preview_pixels;
static int preview_width, preview_height, preview_target = -1;
static char preview_path[PATH_SIZE];
static bool new3ds;
static char cwd[PATH_SIZE] = "sdmc:/";
static char chosen[3][PATH_SIZE];
static int chosen_w[2], chosen_h[2];
static char message[128] = "";
static char export_name[64];
static AudioInfo audio_info;
static uint32_t loop_start_ms, loop_end_ms, fade_ms = 500;
typedef enum { LOOP_TOUCH_NONE, LOOP_TOUCH_START, LOOP_TOUCH_END } LoopTouch;
static unsigned audio_quality = 4;
static unsigned audio_speed = AUDIO_SPEED_NORMAL;
static uint32_t audio_max_ms(void) { return audio_source_max_ms(audio_quality, audio_speed); }
static bool boot_splash;
static bool mode_choice_splash;
static char audio_directory[PATH_SIZE] = "sdmc:/";
static char image_directory[PATH_SIZE] = "sdmc:/";
static int crop_width(int index);
static int crop_display_width(int index) { return index == 0 ? 400 : 320; }
static bool custom_loop, export_zip, icon_from_bottom, audio_failed_prompt;
static bool audio_cancelled;
typedef enum { PREVIEW_IDLE, PREVIEW_LOADING, PREVIEW_PLAYING } PreviewState;
static PreviewState audio_preview_state;
static bool candidate_ready;
static char candidate_path[PATH_SIZE];
static char custom_theme_name[48];
static bool scan_truncated;
static FS_DirectoryEntry scan_batch[32];
static int date_index, date_done, date_total;
static bool render_top(const stbi_uc *src, int sw, int sh, int width, int image_index);
static void show_splash(void);
static void clear_preview(void);

/* The lower screen is composed offscreen, then shown as one complete frame.
   Keep both buffers identical so status overlays preserve the existing menu. */
static void present_frame(void) {
    u8 *completed = gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, NULL, NULL);
    gfxFlushBuffers();
    gfxScreenSwapBuffers(GFX_BOTTOM, false);
    gspWaitForVBlank();
    u8 *next = gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, NULL, NULL);
    if (completed && next && completed != next)
        memcpy(next, completed, 320u * 240u * 3u);
}

static int ends_with(const char *name, const char *ext) {
    size_t a = strlen(name), b = strlen(ext);
    if (a < b) return 0;
    return strcasecmp(name + a - b, ext) == 0;
}

static bool accepted(const char *name) {
    if (phase == 2) return ends_with(name, ".bcstm") ||
                           ends_with(name, ".ogg") || ends_with(name, ".mp3");
    return ends_with(name, ".png") || ends_with(name, ".jpg") || ends_with(name, ".jpeg");
}

static int compare_entries(const void *a, const void *b) {
    const Entry *x = a, *y = b;
    if (x->directory != y->directory) return y->directory - x->directory;
    if (!x->directory && x->dated != y->dated) return y->dated - x->dated;
    if (!x->directory && x->modified != y->modified)
        return x->modified < y->modified ? 1 : -1;
    return strcasecmp(x->name, y->name);
}

static bool scan_directory_fast(void) {
    FS_Archive archive;
    if (R_FAILED(FSUSER_OpenArchive(&archive, ARCHIVE_SDMC, fsMakePath(PATH_EMPTY, ""))))
        return false;
    u16 path[PATH_SIZE] = {0};
    ssize_t length = utf8_to_utf16(path, (const u8 *)(cwd + 5), PATH_SIZE - 1);
    if (length < 0 || length >= PATH_SIZE) { FSUSER_CloseArchive(archive); return false; }
    path[length] = 0;
    Handle directory;
    Result result = FSUSER_OpenDirectory(&directory, archive, fsMakePath(PATH_UTF16, path));
    if (R_FAILED(result)) { FSUSER_CloseArchive(archive); return false; }
    bool okay = true;
    for (;;) {
        u32 read = 0;
        result = FSDIR_Read(directory, &read, 32, scan_batch);
        if (R_FAILED(result)) { okay = false; break; }
        if (!read) break;
        for (u32 i = 0; i < read; ++i) {
            bool folder = (scan_batch[i].attributes & FS_ATTRIBUTE_DIRECTORY) != 0;
            char name[256];
            ssize_t bytes = utf16_to_utf8((u8 *)name, scan_batch[i].name, sizeof(name) - 1);
            if (bytes < 0 || bytes >= (ssize_t)sizeof(name)) continue;
            name[bytes] = 0;
            if (name[0] == '.' || (!folder && !accepted(name))) continue;
            if (count >= MAX_ENTRIES) { scan_truncated = true; continue; }
            Entry *item = &entries[count++];
            strcpy(item->name, name);
            item->directory = folder;
            item->modified = 0;
            item->dated = false;
        }
    }
    FSDIR_Close(directory);
    FSUSER_CloseArchive(archive);
    return okay;
}

static void scan_directory(void) {
    count = cursor = scroll = 0;
    date_index = date_done = date_total = 0;
    scan_truncated = false;
    if (scan_directory_fast()) {
        qsort(entries, count, sizeof(Entry), compare_entries);
        for (int i = 0; i < count; ++i) if (!entries[i].directory) ++date_total;
        return;
    }
    count = 0;
    scan_truncated = false;
    DIR *dir = opendir(cwd);
    if (!dir) { snprintf(message, sizeof(message), "Dossier illisible"); return; }
    struct dirent *de;
    while ((de = readdir(dir))) {
        if (de->d_name[0] == '.') continue;
        char path[PATH_SIZE];
        if (snprintf(path, sizeof(path), "%s%s%s", cwd, strlen(cwd) > 6 ? "/" : "", de->d_name) >= (int)sizeof(path)) continue;
        struct stat info;
        bool folder = false;
#ifdef DT_DIR
        folder = de->d_type == DT_DIR;
#endif
        if (!folder && stat(path, &info) == 0) folder = S_ISDIR(info.st_mode);
        // Some SD drivers cannot stat a root entry even when readdir found it.
        // Keep supported images visible; selection and preview validate them.
        if (!folder && !accepted(de->d_name)) continue;
        if (count >= MAX_ENTRIES) { scan_truncated = true; continue; }
        Entry *item = &entries[count++];
        snprintf(item->name, sizeof(item->name), "%s", de->d_name);
        item->directory = folder;
        item->modified = 0;
        item->dated = false;
    }
    closedir(dir);
    qsort(entries, count, sizeof(Entry), compare_entries);
    for (int i = 0; i < count; ++i) if (!entries[i].directory) ++date_total;
}

static bool update_file_dates(void) {
    if (date_done >= date_total || phase >= 3) return false;
    for (int budget = 0; budget < 2 && date_index < count; ++date_index) {
        Entry *item = &entries[date_index];
        if (item->directory) continue;
        char path[PATH_SIZE];
        if (snprintf(path, sizeof(path), "%s%s%s", cwd,
                     strlen(cwd) > 6 ? "/" : "", item->name) < (int)sizeof(path)) {
            u64 stamp = 0;
            if (R_SUCCEEDED(archive_getmtime(path, &stamp))) {
                item->modified = stamp;
                item->dated = true;
            }
        }
        ++date_done;
        ++budget;
    }
    if (date_done < date_total) return date_done % 10 == 0;
    char selected[256];
    bool selected_dir = count && entries[cursor].directory;
    snprintf(selected, sizeof(selected), "%s", count ? entries[cursor].name : "");
    qsort(entries, count, sizeof(Entry), compare_entries);
    for (int i = 0; i < count; ++i)
        if (entries[i].directory == selected_dir && strcmp(entries[i].name, selected) == 0) {
            cursor = i; break;
        }
    if (cursor < scroll) scroll = cursor;
    if (cursor >= scroll + 5) scroll = cursor - 4;
    return true;
}

static void parent_directory(void) {
    if (strcmp(cwd, "sdmc:/") == 0) {
        if (phase == 2) strcpy(cwd, image_directory);
        if (phase > 0) { phase--; scan_directory(); }
        else { phase = MODE_CHOICE; clear_preview(); show_splash(); }
        return;
    }
    char *slash = strrchr(cwd, '/');
    if (slash && slash > cwd + 5) *slash = 0;
    else strcpy(cwd, "sdmc:/");
    scan_directory();
}

static void enter_directory(const char *name) {
    char next[PATH_SIZE];
    if (snprintf(next, sizeof(next), "%s%s%s", cwd, strlen(cwd) > 6 ? "/" : "", name) >= (int)sizeof(next)) {
        strcpy(message, "Chemin trop long"); return;
    }
    message[0] = 0;
    if (preview_pixels) { clear_preview(); show_splash(); }
    strcpy(cwd, next);
    scan_directory();
}

static void browse_audio(void) {
    phase = 2;
    strcpy(cwd, audio_directory);
    scan_directory();
}

static void browse_image(int screen) {
    phase = screen;
    strcpy(cwd, image_directory);
    scan_directory();
}

static void remember_browse_directory(void) {
    if (phase == 2) strcpy(audio_directory, cwd);
    else strcpy(image_directory, cwd);
}

static void reset_crops(int screen) {
    crop_mode[screen] = CROP_FILL;
    for (int i = 0; i < CROP_MODE_COUNT; ++i) {
        crops[screen][i] = (ImageCrop){i, CROP_BASE_ZOOM, 50, 50};
        focus_ready[screen][i] = false;
    }
}

static void select_image(int screen, const char *path, int width, int height) {
    if (strcmp(chosen[screen], path) != 0 || chosen_w[screen] != width ||
        chosen_h[screen] != height) {
        strcpy(chosen[screen], path);
        chosen_w[screen] = width;
        chosen_h[screen] = height;
        reset_crops(screen);
    }
}

static bool full_path(char *out, size_t size, const char *name) {
    return snprintf(out, size, "%s%s%s", cwd, strlen(cwd) > 6 ? "/" : "", name) < (int)size;
}

static bool image_info(const char *path, int *w, int *h) {
    int c;
    if (!stbi_info(path, w, h, &c)) return false;
    return *w > 0 && *h > 0 && *w <= 4096 && *h <= 4096 && (long long)*w * *h <= 2400000;
}

typedef struct {
    const char *path;
    int *width, *height, *channels;
    stbi_uc *pixels;
    volatile bool done;
} ImageJob;

static void draw_waiting(const char *label, int percent, bool can_cancel) {
    bool fr = locale_is_french();
    char line[32];
    ui_begin("SHIELD THEME MAKER", fr ? "OPERATION EN COURS" : "WORKING");
    ui_box(8, 65, 304, 117, 10, 27, 53);
    ui_text(13, 83, label, 245, 248, 252);
    if (percent >= 0) {
        if (percent > 100) percent = 100;
        snprintf(line, sizeof(line), "%d%%", percent);
        ui_text(13, 111, line, 196, 224, 238);
        ui_box(13, 144, 294, 8, 18, 57, 78);
        ui_box(13, 144, percent*294/100, 8, 24, 211, 244);
    }
    ui_footer(can_cancel ? (fr ? "B : annuler" : "B: cancel") :
                           (fr ? "Veuillez patienter" : "Please wait"));
}

static void image_worker(void *arg) {
    ImageJob *job = arg;
    job->pixels = stbi_load(job->path, job->width, job->height, job->channels, 4);
    job->done = true;
}

static stbi_uc *load_image(const char *path, int *w, int *h, int *channels) {
    if (strncmp(path, "romfs:/", 7) == 0) return stbi_load(path, w, h, channels, 4);
    ImageJob job = {.path = path, .width = w, .height = h, .channels = channels};
    Thread worker = threadCreate(image_worker, &job, 0x20000, 0x30, -2, false);
    if (!worker) return stbi_load(path, w, h, channels, 4);
    u64 start = osGetTime();
    u64 last = 0;
    while (!job.done) {
        u64 now = osGetTime();
        if (now-start >= 200 && now-last >= 250) {
            draw_waiting("Chargement image", -1, false);
            ui_top_status("Chargement image", -1, (unsigned)((now-start)/1000), (unsigned)((now-start)/250));
            present_frame();
            last = now;
        } else gspWaitForVBlank();
    }
    threadJoin(worker, U64_MAX);
    threadFree(worker);
    return job.pixels;
}

static int clamp_focus(int value) { return value < 0 ? 0 : value > 100 ? 100 : value; }

/* The sample map lives off the main stack. */
static SampleMap sample_map;

static int crop_width(int index) {
    return index == 0 ? (boot_splash ? 400 : 412) : 320;
}

static ImageCrop current_crop(int index) {
    if (index < 0 || !chosen[index][0]) return (ImageCrop){CROP_FILL, CROP_BASE_ZOOM, 50, 50};
    return crops[index][crop_mode[index]];
}

static void auto_focus_image(const stbi_uc *src, int sw, int sh, int image_index) {
    int mode = crop_mode[image_index];
    ImageCrop *crop = &crops[image_index][mode];
    image_crop_focus(src, sw, sh, crop_display_width(image_index), 240, crop, false);
    focus_ready[image_index][mode] = true;
}

static bool render_top(const stbi_uc *src, int sw, int sh, int width, int image_index) {
    int texture_width = image_index < 0 ? width : crop_width(image_index);
    bool editing = phase == 3 || phase == 4;
    image_crop_map(&sample_map, sw, sh, width, 240, texture_width, 240,
                   current_crop(image_index), !editing && !new3ds);
    u8 *fb = gfxGetFramebuffer(GFX_TOP, GFX_LEFT, NULL, NULL);
    if (!fb) return false;
    for (int x = 0; x < 400; ++x) for (int y = 0; y < 240; ++y) {
        int r, g, b;
        int display_x = x - (400 - width) / 2;
        if (display_x >= 0 && display_x < width)
            image_crop_sample(src, sw, &sample_map, display_x + (texture_width - width) / 2, y, &r, &g, &b);
        else { r = 6; g = 11; b = 39; }
        size_t p = ((size_t)x * 240 + (239 - y)) * 3;
        fb[p] = b; fb[p+1] = g; fb[p+2] = r;
    }
    return true;
}

static bool cache_top(const char *path, int image_index) {
    if (preview_target == image_index && preview_pixels && strcmp(preview_path, path) == 0)
        return true;
    stbi_image_free(preview_pixels);
    preview_pixels = NULL;
    preview_target = -1;
    int channels;
    preview_pixels = load_image(path, &preview_width, &preview_height, &channels);
    if (!preview_pixels) return false;
    snprintf(preview_path, sizeof(preview_path), "%s", path);
    preview_target = image_index;
    return true;
}

static bool show_top(const char *path, int width, int image_index) {
    if (image_index >= 0) {
        if (!cache_top(path, image_index)) return false;
        return render_top(preview_pixels, preview_width, preview_height, width, image_index);
    }
    int sw, sh, c;
    stbi_uc *src = load_image(path, &sw, &sh, &c);
    if (!src) return false;
    bool ok = render_top(src, sw, sh, width, image_index);
    stbi_image_free(src);
    return ok;
}

static void clear_preview(void) {
    stbi_image_free(preview_pixels);
    preview_pixels = NULL;
    preview_target = -1;
    preview_path[0] = 0;
}

static bool preview_selected(void) {
    if (!cache_top(chosen[edit_target], edit_target)) {
        show_splash();
        return false;
    }
    if (!focus_ready[edit_target][crop_mode[edit_target]])
        auto_focus_image(preview_pixels, preview_width, preview_height, edit_target);
    return render_top(preview_pixels, preview_width, preview_height,
                      edit_target == 0 ? 400 : 320, edit_target);
}

static void show_splash(void) {
    show_top("romfs:/splash.png", 400, -1);
}

static void show_progress(const char *label, unsigned percent);
static void body_top_progress(unsigned rows) { show_progress("Image du haut", rows*100/256); }
static void body_bottom_progress(unsigned rows) { show_progress("Image du bas", rows*100/256); }
static void body_write_progress(unsigned bytes) {
    show_progress("Corps du theme", bytes*100/THEME_BODY_SIZE);
}

static bool fill_texture(u8 *dest, const char *path, int display_w, int image_index) {
    int sw, sh, c;
    stbi_uc *src = load_image(path, &sw, &sh, &c);
    if (!src) return false;
    theme_body_texture(dest, src, sw, sh, display_w, current_crop(image_index), &sample_map,
                       image_index ? body_bottom_progress : body_top_progress);
    stbi_image_free(src);
    return true;
}

static bool write_preview_half(u8 *preview, const char *path, int image_index) {
    int sw, sh, channels;
    stbi_uc *src = load_image(path, &sw, &sh, &channels);
    if (!src) return false;
    int width = image_index == 0 ? 412 : 320;
    image_crop_map(&sample_map, sw, sh, crop_display_width(image_index), 240, width, 240,
                   current_crop(image_index), false);
    for (int y = 0; y < 240; ++y) {
        for (int x = 0; x < 400; ++x) {
            int r = 6, g = 11, b = 39;
            int ix = image_index == 0 ? x + 6 : x - 40;
            if (ix >= 0 && ix < width)
                image_crop_sample(src, sw, &sample_map, ix, y, &r, &g, &b);
            size_t at = ((size_t)(y + image_index * 240) * 400 + x) * 3;
            preview[at] = r; preview[at + 1] = g; preview[at + 2] = b;
        }
        if ((y & 47) == 47)
            show_progress("Creation de l'apercu", (image_index*240+y+1)*100/480);
    }
    stbi_image_free(src);
    return true;
}

typedef struct {
    const char *path;
    const u8 *pixels;
    volatile bool done;
    bool okay;
} PngJob;

static void png_worker(void *arg) {
    PngJob *job = arg;
    job->okay = stbi_write_png(job->path, 400, 480, 3, job->pixels, 400*3) != 0;
    job->done = true;
}

static bool write_preview_png(const char *path, const u8 *pixels) {
    PngJob job = {.path = path, .pixels = pixels};
    Thread worker = threadCreate(png_worker, &job, 0x20000, 0x30, -2, false);
    if (!worker) return stbi_write_png(path, 400, 480, 3, pixels, 400*3) != 0;
    u64 start = osGetTime();
    u64 last = 0;
    while (!job.done) {
        u64 now = osGetTime();
        if (now-last >= 250) {
            draw_waiting("Enregistrement apercu", -1, false);
            ui_top_status("Enregistrement apercu", -1, (unsigned)((now-start)/1000), (unsigned)((now-start)/250));
            present_frame();
            last = now;
        } else gspWaitForVBlank();
    }
    threadJoin(worker, U64_MAX);
    threadFree(worker);
    return job.okay;
}

static bool write_preview(const char *path) {
    u8 *pixels = malloc(400 * 480 * 3);
    if (!pixels) return false;
    bool ok = write_preview_half(pixels, chosen[0], 0) &&
              write_preview_half(pixels, chosen[1], 1) &&
              write_preview_png(path, pixels);
    free(pixels);
    return ok;
}

static bool write_icon(const char *path) {
    int index = icon_from_bottom ? 1 : 0;
    int sw, sh, channels;
    stbi_uc *src = load_image(chosen[index], &sw, &sh, &channels);
    if (!src) return false;
    u8 *pixels = malloc(48 * 48 * 3);
    if (!pixels) { stbi_image_free(src); return false; }
    image_crop_map(&sample_map, sw, sh, 48, 48, 48, 48, current_crop(index), false);
    for (int y = 0; y < 48; ++y)
        for (int x = 0; x < 48; ++x) {
            int r, g, b;
            image_crop_sample(src, sw, &sample_map, x, y, &r, &g, &b);
            size_t at = ((size_t)y * 48 + x) * 3;
            pixels[at] = r; pixels[at + 1] = g; pixels[at + 2] = b;
        }
    bool ok = stbi_write_png(path, 48, 48, 3, pixels, 48 * 3) != 0;
    free(pixels);
    stbi_image_free(src);
    return ok;
}

static void smdh_text(u8 *dest, size_t chars, const char *text) {
    for (size_t i = 0; i + 1 < chars && text[i]; ++i) {
        dest[2*i] = (u8)text[i];
        dest[2*i+1] = 0;
    }
}

static bool smdh_icon(u8 *dest, const stbi_uc *src, int sw, int sh,
                      int width, int image_index) {
    image_crop_map(&sample_map, sw, sh, width, width, width, width, current_crop(image_index), false);
    for (int y = 0; y < width; ++y) for (int x = 0; x < width; ++x) {
        int r, g, b;
        image_crop_sample(src, sw, &sample_map, x, y, &r, &g, &b);
        unsigned tile = (((y >> 3) * (width >> 3) + (x >> 3)) << 6)
            + ((x & 1) | ((y & 1) << 1) | ((x & 2) << 1) |
               ((y & 2) << 2) | ((x & 4) << 2) | ((y & 4) << 3));
        u16 rgb = (u16)(((r & 0xf8) << 8) | ((g & 0xfc) << 3) | (b >> 3));
        dest[2*tile] = rgb & 255; dest[2*tile+1] = rgb >> 8;
    }
    return true;
}

static bool write_smdh(const char *path, const char *label) {
    int index = icon_from_bottom ? 1 : 0;
    int sw, sh, channels;
    stbi_uc *src = load_image(chosen[index], &sw, &sh, &channels);
    if (!src) return false;
    u8 *data = calloc(1, 0x36c0);
    if (!data) { stbi_image_free(src); return false; }
    memcpy(data, "SMDH", 4);
    smdh_text(data + 0x8, 0x40, label);
    smdh_text(data + 0x88, 0x80, "Cree avec Shield Theme Maker");
    smdh_text(data + 0x188, 0x40, "Shield-77");
    smdh_icon(data + 0x2040, src, sw, sh, 24, index);
    smdh_icon(data + 0x24c0, src, sw, sh, 48, index);
    FILE *f = fopen(path, "wb");
    bool ok = f && fwrite(data, 1, 0x36c0, f) == 0x36c0;
    if (f && fclose(f) != 0) ok = false;
    free(data); stbi_image_free(src);
    return ok;
}

static bool valid_bgm(const char *path) {
    return bcstm_validate(path, NULL);
}

static bool find_input_image(char *out, const char *base) {
    const char *extensions[] = { ".png", ".jpg", ".jpeg" };
    for (unsigned i = 0; i < sizeof(extensions) / sizeof(extensions[0]); ++i) {
        snprintf(out, PATH_SIZE, "sdmc:/3ds/ShieldThemeMaker/input/%s%s", base, extensions[i]);
        int w, h;
        if (image_info(out, &w, &h)) return true;
    }
    out[0] = 0;
    return false;
}

static bool automatic_pair(void) {
    if (!find_input_image(chosen[0], "haut") && !find_input_image(chosen[0], "top")) {
        strcpy(message, "Auto: haut.png ou top.png manquant"); return false;
    }
    if (!find_input_image(chosen[1], "bas") && !find_input_image(chosen[1], "bottom")) {
        strcpy(message, "Auto: bas.png ou bottom.png manquant"); return false;
    }
    if (!image_info(chosen[0], &chosen_w[0], &chosen_h[0]) ||
        !image_info(chosen[1], &chosen_w[1], &chosen_h[1])) return false;
    const char *audio_names[] = {"bgm.bcstm", "bgm.ogg", "bgm.mp3"};
    chosen[2][0] = 0;
    for (unsigned i = 0; i < 3; ++i) {
        char path[PATH_SIZE];
        snprintf(path, sizeof(path), "sdmc:/3ds/ShieldThemeMaker/input/%s", audio_names[i]);
        if (access(path, R_OK) == 0 &&
            (i != 0 || valid_bgm(path))) {
            strcpy(chosen[2], path); break;
        }
    }
    phase = 3;
    reset_crops(0);
    reset_crops(1);
    message[0] = 0;
    return true;
}

static bool copy_bgm(const char *source, const char *dest) {
    FILE *in = fopen(source, "rb");
    if (!in) return false;
    FILE *out = fopen(dest, "wb");
    if (!out) { fclose(in); return false; }
    long total = -1;
    if (fseek(in, 0, SEEK_END) == 0) total = ftell(in);
    bool ok = fseek(in, 0, SEEK_SET) == 0;
    u8 buffer[8192]; size_t n;
    size_t copied = 0;
    u64 last_update = osGetTime();
    while (ok && (n = fread(buffer, 1, sizeof(buffer), in)) != 0) {
        if (fwrite(buffer, 1, n, out) != n) { ok = false; break; }
        copied += n;
        u64 now = osGetTime();
        if (now - last_update >= 250) {
            last_update = now;
            unsigned fraction = total > 0 ? (unsigned)((uint64_t)copied * 100 / (size_t)total) : 0;
            show_progress("Copie audio", fraction > 99 ? 99 : fraction);
        }
    }
    if (ferror(in) || fflush(out) != 0) ok = false;
    if (fclose(in) != 0) ok = false;
    if (fclose(out) != 0) ok = false;
    return ok;
}

static void theme_name(char *out, size_t size) {
    const char *base = custom_theme_name[0] ? custom_theme_name : strrchr(chosen[0], '/');
    base = custom_theme_name[0] ? base : (base ? base + 1 : chosen[0]);
    snprintf(out, size, "%s", custom_theme_name[0] ? "" : "Shield_");
    size_t used = strlen(out);
    for (; *base && (custom_theme_name[0] || *base != '.') &&
           used < size - 1 && used < 28; ++base) {
        unsigned char c = (unsigned char)*base;
        out[used++] = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                      (c >= '0' && c <= '9') ? c : '_';
    }
    out[used] = 0;
    if (!used) snprintf(out, size, "Shield_Theme");
}

static void draw_ui(void);
static u64 progress_started;
static void show_progress_detail(const char *label, unsigned percent, bool can_cancel) {
    if (!progress_started) progress_started = osGetTime();
    draw_waiting(label, (int)percent, can_cancel);
    ui_top_status(label, (int)percent, (unsigned)((osGetTime()-progress_started)/1000),
                  (unsigned)(osGetTime()/250));
    present_frame();
}
static void show_progress(const char *label, unsigned percent) {
    show_progress_detail(label, percent, false);
}
static void audio_progress(unsigned percent) {
    show_progress_detail("Conversion audio", percent, true);
}
static void show_audio_preview(PreviewState state) {
    audio_preview_state = state;
    draw_ui();
    ui_top_notice(state == PREVIEW_LOADING ? "Ouverture de l'audio" : "Ecoute (Y/B arreter)");
    present_frame();
}

static void preview_progress(unsigned queued) {
    if (queued && audio_preview_state == PREVIEW_LOADING) show_audio_preview(PREVIEW_PLAYING);
}

static void finish_audio_preview(bool played, bool cancelled, const char *complete) {
    audio_preview_state = PREVIEW_IDLE;
    show_splash();
    snprintf(message, sizeof(message), "%s", cancelled ? "Ecoute arretee" :
             played ? complete : "Apercu audio indisponible");
}

typedef struct {
    const char *path;
    AudioInfo *info;
    atomic_bool done;
    bool okay;
} ProbeJob;

static void probe_worker(void *data) {
    ProbeJob *job = data;
    job->okay = audio_probe(job->path, job->info);
    atomic_store(&job->done, true);
}

static bool probe_music(const char *path, AudioInfo *info) {
    ProbeJob job = {.path = path, .info = info};
    Thread thread = threadCreate(probe_worker, &job, 0x10000, 0x30, -2, false);
    if (!thread) return audio_probe(path, info);
    u64 start = osGetTime(), last = 0;
    while (!atomic_load(&job.done)) {
        u64 now = osGetTime();
        if (now-last >= 250) {
            draw_waiting("Analyse audio", -1, false);
            ui_top_status("Analyse audio", -1, (unsigned)((now-start)/1000),
                          (unsigned)((now-start)/250));
            present_frame();
            last = now;
        }
        gspWaitForVBlank();
    }
    threadJoin(thread, U64_MAX);
    threadFree(thread);
    show_splash();
    return job.okay;
}

static const char *audio_read_message(AudioReadError error) {
    switch (error) {
        case AUDIO_READ_IO: return "Lecture SD impossible";
        case AUDIO_READ_MEMORY: return "Memoire insuffisante";
        case AUDIO_READ_SHORT: return "Audio trop court (min. 1 s)";
        default: return "Audio illisible / non reconnu";
    }
}

static void reset_audio_passage(bool choose_quality) {
    if (choose_quality) {
        audio_speed = AUDIO_SPEED_NORMAL;
        audio_quality = audio_preferred_quality(audio_info.duration_ms, 4);
    }
    loop_start_ms = 0;
    uint32_t limit = audio_max_ms();
    loop_end_ms = audio_info.duration_ms < limit ? audio_info.duration_ms : limit;
    fade_ms = 500;
    custom_loop = candidate_ready = false;
}

static uint32_t audio_passage_end(void) {
    uint32_t limit = audio_max_ms();
    return loop_end_ms - loop_start_ms > limit ? loop_start_ms + limit : loop_end_ms;
}

static bool update_loop_touch(LoopTouch *drag, u32 keys, u32 held) {
    if (!(held & KEY_TOUCH) || audio_info.duration_ms < 1000) {
        *drag = LOOP_TOUCH_NONE;
        return false;
    }

    touchPosition touch;
    hidTouchRead(&touch);
    if (keys & KEY_TOUCH) {
        *drag = LOOP_TOUCH_NONE;
        if (touch.px >= 188 && touch.px <= 306 && touch.py >= 78 && touch.py <= 95) {
            if (!custom_loop) return false;
            loop_start_ms = 0;
            uint32_t limit = audio_max_ms();
            loop_end_ms = audio_info.duration_ms < limit ? audio_info.duration_ms : limit;
            custom_loop = false;
            return true;
        }
        if (touch.px < 14 || touch.px > 306 || touch.py < 153 || touch.py > 188)
            return false;
        *drag = touch.py < 171 ? LOOP_TOUCH_START : LOOP_TOUCH_END;
    }
    if (*drag == LOOP_TOUCH_NONE) return false;

    uint32_t duration = audio_info.duration_ms;
    uint32_t at = touch.px <= 18 ? 0 : touch.px >= 298 ? duration :
                  ((uint64_t)(touch.px - 18) * duration / 280 / 100) * 100;
    uint32_t start = loop_start_ms, end = loop_end_ms;
    const uint32_t minimum = 1000;
    uint32_t limit = audio_max_ms();
    if (*drag == LOOP_TOUCH_START) {
        start = at > duration - minimum ? duration - minimum : at;
        if (end < start + minimum || end - start > limit)
            end = duration - start < limit ? duration : start + limit;
    } else {
        end = at < minimum ? minimum : at;
        if (end < start + minimum || end - start > limit)
            start = end > limit ? end - limit : 0;
    }
    bool changed = !custom_loop || start != loop_start_ms || end != loop_end_ms;
    custom_loop = true;
    loop_start_ms = start;
    loop_end_ms = end;
    return changed;
}

static bool prepare_audio(void) {
    audio_cancelled = false;
    if (!chosen[2][0]) return true;
    if (ends_with(chosen[2], ".bcstm")) return valid_bgm(chosen[2]);
    if (!candidate_path[0]) return false;
    if (candidate_ready && valid_bgm(candidate_path)) return true;
    remove(candidate_path);
    progress_started = 0;
    candidate_ready = convert_audio_to_bcstm(chosen[2], candidate_path,
                      loop_start_ms, audio_passage_end(), fade_ms, !custom_loop,
                      audio_quality, audio_speed, audio_progress, &audio_cancelled);
    return candidate_ready;
}

static bool valid_smdh(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    u8 h[8];
    bool ok = fread(h, 1, sizeof(h), f) == sizeof(h) && memcmp(h, "SMDH", 4) == 0;
    if (fseek(f, 0, SEEK_END) != 0 || ftell(f) != 0x36c0) ok = false;
    fclose(f);
    return ok;
}

static void clean_stage(const char *folder) {
    const char *names[] = {"body_LZ.bin", "preview.png", "icon.png", "info.smdh", "bgm.bcstm", "bgm.ogg"};
    for (unsigned i = 0; i < 6; ++i) {
        char path[PATH_SIZE];
        if (snprintf(path, sizeof(path), "%s/%s", folder, names[i]) < (int)sizeof(path))
            remove(path);
    }
    rmdir(folder);
}

typedef struct {
    atomic_uint stage, percent;
    atomic_bool cancel, audio_entry;
} ArchiveStatus;

enum { ARCHIVE_BUILD = 91, ARCHIVE_WRITE, ARCHIVE_CHECK, ARCHIVE_FINALIZE };

static bool archive_progress(uint64_t done, uint64_t total, const char *entry, void *context) {
    ArchiveStatus *status = context;
    unsigned value = total ? (unsigned)(done*100/total) : 0;
    atomic_store(&status->percent, value > 99 ? 99 : value);
    atomic_store(&status->audio_entry, entry && strncmp(entry, "bgm.", 4) == 0);
    return !atomic_load(&status->cancel);
}

static void archive_stage(ArchiveStatus *status, unsigned stage) {
    atomic_store(&status->percent, 0);
    atomic_store(&status->audio_entry, false);
    atomic_store(&status->stage, stage);
}

static bool package_zip(ArchiveStatus *status, const char *temporary_zip,
                        const char *folder, const char *const *names,
                        const char *const *sources, size_t count) {
    archive_stage(status, ARCHIVE_WRITE);
    if (!zip_store_progress(temporary_zip, folder, names, sources, count,
                             archive_progress, status)) return false;
    archive_stage(status, ARCHIVE_CHECK);
    return zip_verify_progress(temporary_zip, names, count, archive_progress, status);
}

static void show_archive_progress(ArchiveStatus *status, const char *preparing, unsigned asset_pct) {
    if (atomic_load(&status->cancel)) {
        draw_waiting("Annulation en cours", -1, false);
        ui_top_notice("Annulation en cours");
        present_frame();
        return;
    }
    unsigned stage = atomic_load(&status->stage);
    if (stage == ARCHIVE_FINALIZE) {
        draw_waiting("Finalisation", -1, false);
        ui_top_notice("Finalisation");
        present_frame();
    } else if (stage == ARCHIVE_WRITE || stage == ARCHIVE_CHECK) {
        show_progress_detail(stage == ARCHIVE_CHECK ? "Verification ZIP" :
                             atomic_load(&status->audio_entry) ? "Ecriture ZIP : audio" : "Ecriture ZIP",
                             atomic_load(&status->percent), true);
    } else show_progress_detail(preparing, asset_pct, true);
}

typedef struct {
    char folder[160], final[160], temporary_zip[192];
    const char *bcstm, *ogg;
    bool zip, music, ogg_preview;
    ArchiveStatus archive;
    atomic_bool done;
    bool okay;
} ExportJob;

static void export_worker(void *arg) {
    ExportJob *job = arg;
    bool ok;
    if (job->zip) {
        const char *names[] = {"body_LZ.bin", "preview.png", "icon.png", "info.smdh", "bgm.bcstm", "bgm.ogg"};
        size_t count = job->ogg_preview ? 6 : job->music ? 5 : 4;
        const char *sources[] = {NULL, NULL, NULL, NULL, job->bcstm, job->ogg};
        ok = package_zip(&job->archive, job->temporary_zip, job->folder, names, sources, count);
        archive_stage(&job->archive, ARCHIVE_FINALIZE);
        if (ok) ok = !atomic_load(&job->archive.cancel) && access(job->final, F_OK) != 0 &&
                     rename(job->temporary_zip, job->final) == 0;
        if (!ok) remove(job->temporary_zip);
        clean_stage(job->folder);
    } else {
        archive_stage(&job->archive, ARCHIVE_FINALIZE);
        ok = access(job->final, F_OK) != 0 &&
             rename(job->folder, job->final) == 0;
        if (!ok) clean_stage(job->folder);
    }
    job->okay = ok;
    atomic_store(&job->done, true);
}

static bool generate_theme(void) {
    audio_failed_prompt = false;
    progress_started = 0;
    show_progress("Verification", 1);
    int w, h;
    if (!image_info(chosen[0], &w, &h) || !image_info(chosen[1], &w, &h)) {
        strcpy(message, "Image invalide ou trop grande"); return false;
    }
    if (chosen[2][0] && !prepare_audio()) {
        audio_failed_prompt = !audio_cancelled;
        strcpy(message, audio_cancelled ? "Operation annulee" : "Audio invalide: sans musique ?");
        return false;
    }
    progress_started = 0;
    aptSetSleepAllowed(false);
    mkdir("sdmc:/themes", 0777);
    DIR *themes = opendir("sdmc:/themes");
    if (!themes) { strcpy(message, "Dossier themes inaccessible"); aptSetSleepAllowed(true); return false; }
    closedir(themes);
    char name[48], folder[160], final[160], other[160];
    char body_path[192], bgm_path[192], ogg_path[192], preview_path[192], icon_path[192], smdh_path[192];
    theme_name(name, sizeof(name));
    int suffix;
    for (suffix = 0; suffix < 10000; ++suffix) {
        char label[64];
        if (suffix) snprintf(label, sizeof(label), "%s_%d", name, suffix);
        else snprintf(label, sizeof(label), "%s", name);
        snprintf(final, sizeof(final), "sdmc:/themes/%s%s", label, export_zip ? ".zip" : "");
        snprintf(other, sizeof(other), "sdmc:/themes/%s%s", label, export_zip ? "" : ".zip");
        if (access(final, F_OK) != 0 && access(other, F_OK) != 0) break;
    }
    if (suffix == 10000) { strcpy(message, "Trop de themes du meme nom"); aptSetSleepAllowed(true); return false; }
    bool created = false;
    for (int attempt = 0; attempt < 100 && !created; ++attempt) {
        snprintf(folder, sizeof(folder), "sdmc:/3ds/ShieldThemeMaker/.stage-%llu-%d",
                 (unsigned long long)osGetTime(), attempt);
        if (access(folder, F_OK) != 0) created = mkdir(folder, 0777) == 0;
    }
    if (!created) { strcpy(message, "Espace temporaire indisponible"); aptSetSleepAllowed(true); return false; }
    show_progress("Preparation", 0);
    snprintf(body_path, sizeof(body_path), "%s/body_LZ.bin", folder);
    snprintf(bgm_path, sizeof(bgm_path), "%s/bgm.bcstm", folder);
    snprintf(ogg_path, sizeof(ogg_path), "%s/bgm.ogg", folder);
    snprintf(preview_path, sizeof(preview_path), "%s/preview.png", folder);
    snprintf(icon_path, sizeof(icon_path), "%s/icon.png", folder);
    snprintf(smdh_path, sizeof(smdh_path), "%s/info.smdh", folder);
    u8 *body = calloc(1, THEME_BODY_SIZE);
    if (!body) { clean_stage(folder); strcpy(message, "Memoire insuffisante"); aptSetSleepAllowed(true); return false; }
    theme_body_header(body, chosen[2][0] != 0);
    bool ok = fill_texture(body + THEME_BODY_HEADER, chosen[0], 412, 0)
           && fill_texture(body + THEME_BODY_HEADER + THEME_TEX_BYTES, chosen[1], 320, 1);
    if (ok) {
        FILE *out = fopen(body_path, "wb");
        ok = out && theme_body_write(out, body, body_write_progress);
        if (out && fclose(out) != 0) ok = false;
    }
    free(body);
    if (ok) ok = theme_body_valid(body_path);
    if (ok) ok = write_preview(preview_path);
    if (ok) show_progress("Creation de l'icone", 0);
    if (ok) ok = write_icon(icon_path);
    if (ok) ok = write_smdh(smdh_path, name) && valid_smdh(smdh_path);
    if (ok) {
        int pw, ph, iw, ih, c;
        ok = stbi_info(preview_path, &pw, &ph, &c) && pw == 400 && ph == 480 &&
             stbi_info(icon_path, &iw, &ih, &c) && iw == 48 && ih == 48;
    }
    const char *bcstm_input = chosen[2][0] ?
        (ends_with(chosen[2], ".bcstm") ? chosen[2] : candidate_path) : NULL;
    const char *ogg_input = ends_with(chosen[2], ".ogg") ? chosen[2] : NULL;
    if (ok && bcstm_input && !export_zip) {
        show_progress("Copie audio", 0);
        ok = copy_bgm(bcstm_input, bgm_path) && valid_bgm(bgm_path);
        if (ok && ogg_input) {
            AudioInfo preview_info;
            ok = copy_bgm(ogg_input, ogg_path) && audio_probe(ogg_path, &preview_info);
        }
        audio_failed_prompt = !ok;
    }
    if (ok) show_progress("Controle des fichiers", 0);
    if (!ok) {
        clean_stage(folder);
        strcpy(message, audio_failed_prompt ? "Audio invalide: sans musique ?" :
                "Export echoue (SD / memoire)");
        aptSetSleepAllowed(true);
        return false;
    }
    ExportJob job = {.zip = export_zip, .music = bcstm_input != NULL, .ogg_preview = ogg_input != NULL,
                     .bcstm = bcstm_input, .ogg = ogg_input, .archive = {.stage = ARCHIVE_BUILD}};
    snprintf(job.folder, sizeof(job.folder), "%s", folder);
    snprintf(job.final, sizeof(job.final), "%s", final);
    snprintf(job.temporary_zip, sizeof(job.temporary_zip), "%s.zip", folder);
    Thread worker = threadCreate(export_worker, &job, 0x10000, 0x30, -2, false);
    if (worker) {
        u64 last_update = 0;
        while (!atomic_load(&job.done)) {
            hidScanInput();
            bool quitting = !aptMainLoop();
            if (job.zip && (quitting || (hidKeysDown() & KEY_B)) &&
                atomic_load(&job.archive.stage) != ARCHIVE_FINALIZE)
                atomic_store(&job.archive.cancel, true);
            u64 now = osGetTime();
            if (now - last_update >= 250) {
                show_archive_progress(&job.archive, "Preparation", 0);
                last_update = now;
            }
            gspWaitForVBlank();
        }
        threadJoin(worker, U64_MAX);
        threadFree(worker);
    } else {
        clean_stage(folder);
        strcpy(message, "Export final impossible");
        aptSetSleepAllowed(true);
        return false;
    }
    ok = job.okay;
    if (!ok) {
        strcpy(message, atomic_load(&job.archive.cancel) ? "Operation annulee" : "Export final impossible");
        aptSetSleepAllowed(true);
        return false;
    }
    snprintf(export_name, sizeof(export_name), "%s", strrchr(final, '/') + 1);
    aptSetSleepAllowed(true);
    return true;
}

typedef struct {
    char folder[160], final[160], temporary_zip[192], label[48];
    atomic_uint stage;
    ArchiveStatus archive;
    atomic_bool done;
    bool okay;
} SplashJob;

static void splash_worker(void *arg) {
    SplashJob *job = arg;
    u8 *preview = malloc(400*480*3);
    bool ok = preview != NULL;
    char path[192];
    for (int i = 0; i < 2 && ok && !atomic_load(&job->archive.cancel); ++i) {
        snprintf(path, sizeof(path), "%s/%s", job->folder, splash_names[i]);
        int sw, sh;
        stbi_uc *src = stbi_load(chosen[i], &sw, &sh, NULL, 4);
        ok = src && splash_write_screen(path, preview, i, src, sw, sh,
                                        current_crop(i), &sample_map);
        stbi_image_free(src);
        atomic_store(&job->stage, i ? 60 : 35);
    }
    if (ok && !atomic_load(&job->archive.cancel)) {
        snprintf(path, sizeof(path), "%s/%s", job->folder, splash_names[2]);
        ok = stbi_write_png(path, 400, 480, 3, preview, 400*3) &&
             splash_write_metadata(job->folder, job->label, preview) &&
             splash_files_valid(job->folder, true);
    }
    free(preview);
    atomic_store(&job->stage, 80);
    if (ok && !atomic_load(&job->archive.cancel))
        ok = package_zip(&job->archive, job->temporary_zip, job->folder, splash_names, NULL, 5);
    archive_stage(&job->archive, ARCHIVE_FINALIZE);
    job->okay = ok && !atomic_load(&job->archive.cancel) &&
                access(job->final, F_OK) != 0 && rename(job->temporary_zip, job->final) == 0;
    if (!job->okay) remove(job->temporary_zip);
    for (unsigned i = 0; i < 5; ++i) {
        snprintf(path, sizeof(path), "%s/%s", job->folder, splash_names[i]);
        remove(path);
    }
    rmdir(job->folder);
    atomic_store(&job->done, true);
}

static bool generate_splash(void) {
    int w, h;
    if (!image_info(chosen[0], &w, &h) || !image_info(chosen[1], &w, &h)) {
        strcpy(message, "Image invalide ou trop grande"); return false;
    }
    mkdir("sdmc:/Splashes", 0777);
    SplashJob job = {.stage = 5, .archive = {.stage = ARCHIVE_BUILD}};
    char name[48];
    theme_name(name, sizeof(name));
    unsigned suffix = 0;
    do {
        if (suffix) snprintf(job.label, sizeof(job.label), "%.28s_%u", name, suffix);
        else snprintf(job.label, sizeof(job.label), "%s", name);
        snprintf(job.final, sizeof(job.final), "sdmc:/Splashes/%s.zip", job.label);
        ++suffix;
    } while (suffix <= 10000 && access(job.final, F_OK) == 0);
    if (access(job.final, F_OK) == 0) {
        strcpy(message, "Trop de themes du meme nom"); return false;
    }
    bool created = false;
    for (unsigned i = 0; i < 100 && !created; ++i) {
        snprintf(job.folder, sizeof(job.folder), "sdmc:/Splashes/.shield-%llu-%u",
                 (unsigned long long)osGetTime(), i);
        created = mkdir(job.folder, 0777) == 0;
    }
    if (!created) { strcpy(message, "Espace temporaire indisponible"); return false; }
    snprintf(job.temporary_zip, sizeof(job.temporary_zip), "%s/build.zip", job.folder);
    progress_started = 0;
    aptSetSleepAllowed(false);
    Thread worker = threadCreate(splash_worker, &job, 0x20000, 0x30, -2, false);
    if (worker) {
        u64 previous = 0;
        while (!atomic_load(&job.done)) {
            hidScanInput();
            if ((!aptMainLoop() || (hidKeysDown() & (KEY_B | KEY_START))) &&
                atomic_load(&job.archive.stage) != ARCHIVE_FINALIZE)
                atomic_store(&job.archive.cancel, true);
            u64 now = osGetTime();
            if (now-previous >= 250) {
                show_archive_progress(&job.archive, "Preparation du splash", atomic_load(&job.stage));
                previous = now;
            }
            gspWaitForVBlank();
        }
        threadJoin(worker, U64_MAX);
        threadFree(worker);
    } else rmdir(job.folder);
    aptSetSleepAllowed(true);
    if (!job.okay) {
        strcpy(message, atomic_load(&job.archive.cancel) ? "Operation annulee" : "Export echoue (SD / memoire)");
        return false;
    }
    snprintf(export_name, sizeof(export_name), "%s.zip", job.label);
    return true;
}

static const char *short_name(const char *path) {
    const char *p = strrchr(path, '/'); return p ? p + 1 : path;
}

enum { CROP_PAD_X = 174, CROP_PAD_Y = 124, CROP_PAD_W = 132, CROP_PAD_H = 78 };

typedef struct { int x, y, width, height; } CropPad;

static CropPad crop_pad(int index) {
    int sw = chosen_w[index], sh = chosen_h[index];
    if (sw < 1 || sh < 1) return (CropPad){0};
    int w = CROP_PAD_W-10, h = CROP_PAD_H-28;
    if (sw*h > sh*w) h = sh*w/sw;
    else w = sw*h/sh;
    if (w < 2) w = 2;
    if (h < 2) h = 2;
    return (CropPad){CROP_PAD_X+(CROP_PAD_W-w)/2, CROP_PAD_Y+18+(CROP_PAD_H-18-h)/2,
                      w, h};
}

static void draw_crop_pad(int index, ImageCropView view) {
    CropPad pad = crop_pad(index);
    ui_box(CROP_PAD_X, CROP_PAD_Y, CROP_PAD_W, CROP_PAD_H, 8, 38, 69);
    ui_text(CROP_PAD_X+10, CROP_PAD_Y+2,
            (view.pan_x || view.pan_y) ? (locale_is_french() ? "Glisse ici" : "Drag here") :
                                        (locale_is_french() ? "Image fixe" : "Image fixed"),
            196, 224, 238);
    if (!pad.width) return;
    int64_t sw = (int64_t)chosen_w[index] << 16, sh = (int64_t)chosen_h[index] << 16;
    int64_t left = view.x < 0 ? 0 : view.x, top = view.y < 0 ? 0 : view.y;
    int64_t right = view.x+view.width > sw ? sw : view.x+view.width;
    int64_t bottom = view.y+view.height > sh ? sh : view.y+view.height;
    int x1 = left*pad.width/sw, x2 = (right*pad.width+sw-1)/sw;
    int y1 = top*pad.height/sh, y2 = (bottom*pad.height+sh-1)/sh;
    if (x1 >= pad.width) x1 = pad.width-1;
    if (y1 >= pad.height) y1 = pad.height-1;
    if (x2 <= x1) x2 = x1+1;
    if (y2 <= y1) y2 = y1+1;
    ui_box(pad.x-1, pad.y-1, pad.width+2, pad.height+2, 90, 143, 170);
    ui_box(pad.x, pad.y, pad.width, pad.height, 17, 54, 77);
    u8 r = index ? 255 : 24, g = index ? 194 : 211, b = index ? 44 : 244;
    ui_box(pad.x+x1, pad.y+y1, x2-x1, 1, r, g, b);
    ui_box(pad.x+x1, pad.y+y2-1, x2-x1, 1, r, g, b);
    ui_box(pad.x+x1, pad.y+y1, 1, y2-y1, r, g, b);
    ui_box(pad.x+x2-1, pad.y+y1, 1, y2-y1, r, g, b);
}

static void draw_crop_controls(int index) {
    bool fr = locale_is_french();
    int mode = crop_mode[index];
    ImageCrop crop = current_crop(index);
    ImageCropView view = image_crop_view(chosen_w[index], chosen_h[index],
                                         crop_display_width(index), 240, crop);
    const char *names[] = {fr ? "Remplir" : "Fill", fr ? "Entiere" : "Whole",
                           fr ? "Prolonger" : "Extend"};
    const char *explanation[] = {
        fr ? "Remplit, peut couper les bords" : "Fills, may crop the edges",
        fr ? "Tout voir, avec des bandes" : "Shows all, with dark bars",
        fr ? "Etend les pixels des bords" : "Extends the edge pixels"
    };
    char line[40];
    snprintf(line, sizeof(line), "%.29s", short_name(chosen[index]));
    ui_text(13, 55, line, 196, 224, 238);
    for (int i = 0; i < CROP_MODE_COUNT; ++i) {
        int left = 8+i*102;
        ui_box(left, 75, 100, 24, 16, i == mode ? 96 : 48, i == mode ? 130 : 80);
        ui_text(left+(100-(int)strlen(names[i])*10)/2, 79, names[i], 245, 248, 252);
        if (i == mode) ui_box(left, 97, 100, 2, 24, 211, 244);
    }
    ui_text(13, 104, explanation[mode], 196, 224, 238);
    snprintf(line, sizeof(line), "Zoom : %d%%", crop.zoom);
    ui_text(13, 125, line, 245, 248, 252);
    ui_text(13, 143, mode == CROP_WHOLE ? (fr ? "Zoom fixe" : "Fixed zoom") :
              "L -    R +", 151, 221, 244);
    ui_text(13, 162, (view.pan_x || view.pan_y) ? (fr ? "Croix : bouger" : "D-pad : move") :
                     (fr ? "Image centree" : "Image centered"), 196, 224, 238);
    if (view.pan_x || view.pan_y)
        ui_text(13, 181, fr ? "Y : cadrer auto" : "Y : auto frame", 196, 224, 238);
    draw_crop_pad(index, view);
    ui_footer(fr ? "X mode  A valider  B retour" : "X mode  A confirm  B back");
}

static bool update_crop_controls(int index, u32 keys, u32 held) {
    int mode = crop_mode[index];
    int sw = chosen_w[index], sh = chosen_h[index], dw = crop_display_width(index);
    if (sw <= 0 || sh <= 0) return false;
    touchPosition touch = {0};
    if (held & KEY_TOUCH) hidTouchRead(&touch);
    else crop_touch = false;
    if (keys & KEY_TOUCH) {
        crop_touch = touch.px >= CROP_PAD_X && touch.px < CROP_PAD_X+CROP_PAD_W &&
                     touch.py >= CROP_PAD_Y && touch.py < CROP_PAD_Y+CROP_PAD_H;
        if (touch.py >= 75 && touch.py < 99 && touch.px >= 8 && touch.px < 312) {
            int tab = (touch.px-8)/102;
            if ((touch.px-8)%102 < 100 && tab != mode) {
                crop_mode[index] = tab;
                return true;
            }
        }
    }
    if (keys & KEY_X) {
        crop_mode[index] = (mode+1)%CROP_MODE_COUNT;
        return true;
    }
    ImageCrop *crop = &crops[index][mode];
    ImageCropView view = image_crop_view(sw, sh, dw, 240, *crop);
    if ((keys & KEY_Y) && (!preview_pixels || view.pan_x || view.pan_y)) {
        focus_ready[index][mode] = false;
        return true;
    }
    int zoom = !!(keys & KEY_R) - !!(keys & KEY_L);
    bool changed = image_crop_zoom(crop, sw, sh, dw, 240, zoom);
    int dx = 16*(!!(keys & KEY_RIGHT) - !!(keys & KEY_LEFT));
    int dy = 16*(!!(keys & KEY_DOWN) - !!(keys & KEY_UP));
    changed |= image_crop_pan(crop, sw, sh, dw, 240, dx, dy);
    if (crop_touch && (held & KEY_TOUCH)) {
        CropPad pad = crop_pad(index);
        int x = clamp_focus(((int)touch.px-pad.x)*100/(pad.width-1));
        int y = clamp_focus(((int)touch.py-pad.y)*100/(pad.height-1));
        changed |= image_crop_place(crop, sw, sh, dw, 240, x, y);
    }
    if (changed) focus_ready[index][mode] = true;
    return changed;
}

static void draw_ui(void) {
    bool fr = locale_is_french();
    if (phase == MODE_CHOICE) {
        ui_begin("SHIELD THEME MAKER", fr ? "NOUVELLE CREATION" : "NEW CREATION");
        ui_box(7, 58, 306, 130, 10, 27, 53);
        ui_box(11, mode_choice_splash ? 117 : 72, 298, 24, 16, 96, 130);
        ui_text(18, 73, fr ? "Creer un theme HOME" : "Create a HOME theme", 245, 248, 252);
        ui_text(18, 97, fr ? "Images et musique en option" : "Images and optional music", 170, 222, 246);
        ui_text(18, 118, fr ? "Creer un Boot Splash" : "Create a Boot Splash", 245, 248, 252);
        ui_text(18, 142, fr ? "Images au demarrage" : "Images shown at boot", 170, 222, 246);
        ui_footer(fr ? "A ouvrir  SELECT options" : "A open  SELECT options");
        return;
    }
    const char *step = phase == 0 ? "1/7  IMAGE DU HAUT" :
                       phase == 1 ? "2/7  IMAGE DU BAS" :
                       phase == 2 ? "3/7  MUSIQUE (OPTION)" :
                       phase == 3 ? "4/7  CADRAGE HAUT" :
                       phase == 4 ? "4/7  CADRAGE BAS" :
                       phase == 5 ? "5/7  BOUCLE AUDIO" :
                       phase == 6 ? "6/7  FORMAT DE SORTIE" :
                       phase == 7 ? (fr ? "7/7  CONFIRMATION" : "7/7  CONFIRM") :
                       phase == 9 ? "AUDIO NON VALIDE" : "THEME TERMINE";
    if (boot_splash) {
        step = phase == 0 ? (fr ? "1/5  IMAGE DU HAUT" : "1/5  TOP IMAGE") :
               phase == 1 ? (fr ? "2/5  IMAGE DU BAS" : "2/5  BOTTOM IMAGE") :
               phase == 3 ? (fr ? "3/5  CADRAGE HAUT" : "3/5  CROP TOP") :
               phase == 4 ? (fr ? "4/5  CADRAGE BAS" : "4/5  CROP BOTTOM") :
               phase == 7 ? (fr ? "5/5  CONFIRMATION" : "5/5  CONFIRM") :
                            (fr ? "SPLASH TERMINE" : "SPLASH COMPLETE");
    }
    ui_begin("SHIELD THEME MAKER v0.3.5", step);
    ui_box(7, 58, 306, 130, 10, 27, 53);
    if (phase < 3) {
        char line[64];
        snprintf(line, sizeof(line), tr("Haut: %.23s"), chosen[0][0] ? short_name(chosen[0]) : tr("a choisir"));
        ui_text(13, 58, line, 245, 248, 252);
        snprintf(line, sizeof(line), tr("Bas:  %.23s"), chosen[1][0] ? short_name(chosen[1]) : tr("a choisir"));
        ui_text(13, 75, line, 245, 248, 252);
        snprintf(line, sizeof(line), "%.30s", cwd);
        ui_text(13, 92, line, 132, 218, 242);
        for (int i = scroll; i < count && i < scroll + 5; ++i) {
            int y = 110 + (i - scroll) * 16;
            if (i == cursor) ui_box(11, y-1, 298, 17, 16, 96, 130);
            snprintf(line, sizeof(line), "%c %.27s", entries[i].directory ? '+' : ' ', entries[i].name);
            ui_text(16, y, line, i == cursor ? 255 : 213, 245, 250);
        }
        if (!count) ui_text(13, 128, "Aucun fichier compatible", 235, 220, 194);
        if (date_done < date_total) {
            snprintf(line, sizeof(line), "%s %d/%d", tr("Tri par date"), date_done, date_total);
            ui_text(13, 190, line, 255, 213, 146);
        } else if (scan_truncated) ui_text(13, 190, "Liste limitee a 512 fichiers", 255, 213, 146);
        ui_footer(phase == 2 ?
            (fr ? "A choix Y lire X sans R audio B" : "A pick Y play X skip R audio B") :
            boot_splash && phase == 1 ?
            (fr ? "Y voir X meme A bas B retour" : "Y view X reuse A bottom B back") :
            phase == 0 ?
            (locale_is_french() ? "Y voir A HAUT B retour" : "Y view A TOP B back") :
            (locale_is_french() ? "Y voir A BAS B retour" : "Y view A BOTTOM B back"));
    } else if (phase == 3 || phase == 4) {
        draw_crop_controls(phase - 3);
    } else if (phase == 5) {
        char line[48];
        unsigned ms = audio_info.duration_ms;
        AudioProfile profile = audio_profile(audio_quality);
        uint32_t passage_end = audio_passage_end();
        unsigned loop_seconds = (uint64_t)(passage_end - loop_start_ms) * AUDIO_SPEED_NORMAL /
                                (audio_speed * 1000u);
        unsigned max_seconds = profile.max_ms / 1000u;
        char speed[16];
        int change = (int)audio_speed - (int)AUDIO_SPEED_NORMAL;
        unsigned magnitude = (unsigned)abs(change);
        const char *sign = change < 0 ? "-" : change > 0 ? "+" : "";
        if (magnitude % 10)
            snprintf(speed, sizeof(speed), "%s%u%c%u%%", sign, magnitude/10,
                     fr ? ',' : '.', magnitude%10);
        else
            snprintf(speed, sizeof(speed), "%s%u%%", sign, magnitude/10);
        snprintf(line, sizeof(line), locale_is_french() ?
                 "H/B Qualite: %lu kHz" : "Up/Down quality: %lu kHz",
                 (unsigned long)(profile.rate/1000));
        ui_text(13, 61, line, 24, 211, 244);
        snprintf(line, sizeof(line), "< > Pitch: %s", speed);
        ui_text(13, 97, line, 24, 211, 244);
        snprintf(line, sizeof(line), "%s %s%u:%02u", fr ? "Piste" : "Track",
                 audio_info.approximate ? "~" : "", ms/60000, ms/1000%60);
        ui_text(13, 79, line, 245, 248, 252);
        ui_box(188, 78, 118, 17, 18, 57, 78);
        ui_text(192, 79, custom_loop ? (fr ? "Retour auto" : "Reset auto") : "AUTO",
                24, 211, 244);
        snprintf(line, sizeof(line), fr ? "D: %lu:%02lu" : "S: %lu:%02lu",
                 (unsigned long)(loop_start_ms/60000),
                 (unsigned long)(loop_start_ms/1000%60));
        ui_text(185, 97, line, 245, 248, 252);
        snprintf(line, sizeof(line), fr ? "F: %lu:%02lu" : "E: %lu:%02lu",
                 (unsigned long)(loop_end_ms/60000),
                 (unsigned long)(loop_end_ms/1000%60));
        ui_text(185, 117, line, 245, 248, 252);
        snprintf(line, sizeof(line), "%s: %u:%02u", fr ? "Boucle" : "Loop",
                 loop_seconds/60, loop_seconds%60);
        ui_text(13, 117, line, 245, 248, 252);
        snprintf(line, sizeof(line), locale_is_french() ?
                 "L/R: %lu,%lu s" : "L/R: %lu.%lu s",
                 (unsigned long)(fade_ms / 1000),
                 (unsigned long)(fade_ms % 1000 / 100));
        ui_text(13, 137, line, 245, 248, 252);
        if (passage_end < loop_end_ms) {
            snprintf(line, sizeof(line), fr ? "Joue: %lu:%02lu" : "Plays: %lu:%02lu",
                     (unsigned long)(passage_end/60000),
                     (unsigned long)(passage_end/1000%60));
            ui_text(155, 137, line, 255, 194, 44);
        } else {
            snprintf(line, sizeof(line), "Max: %u:%02u", max_seconds/60, max_seconds%60);
            ui_text(191, 137, line, 196, 224, 238);
        }
        ui_box(18, 159, 280, 6, 18, 57, 78);
        ui_box(18, 177, 280, 6, 18, 57, 78);
        ui_text(7, 154, locale_is_french() ? "D" : "S", 24, 211, 244);
        ui_text(7, 172, locale_is_french() ? "F" : "E", 255, 194, 44);
        if (audio_info.duration_ms) {
            int sx = 18 + (uint64_t)loop_start_ms * 277 / audio_info.duration_ms;
            int ex = 18 + (uint64_t)loop_end_ms * 277 / audio_info.duration_ms;
            ui_box(sx, 155, 4, 14, 24, 211, 244);
            ui_box(ex, 173, 4, 14, 255, 194, 44);
        }
        ui_text(13, 192, fr ? "Boucle: touche les barres" : "Loop: touch the bars",
                196, 224, 238);
        ui_footer(fr ? "Y lire  A suite  B retour" : "Y play  A next  B back");
    } else if (phase == 6) {
        ui_text(13, 65, "FORMAT POUR ANEMONE3DS", 245, 248, 252);
        ui_text(13, 95, export_zip ? "> ARCHIVE ZIP" : "> DOSSIER CLASSIQUE", 24, 211, 244);
        ui_text(13, 123, icon_from_bottom ? "Icone: image du BAS" : "Icone: image du HAUT", 245, 248, 252);
        ui_text(13, 166, "Aucun theme existant ecrase", 196, 224, 238);
        ui_footer("X format  Y icone  A suite  B");
    } else if (phase == 7) {
        char line[48];
        snprintf(line, sizeof(line), tr("Haut: %.23s"), short_name(chosen[0])); ui_text(13, 66, line, 245, 248, 252);
        snprintf(line, sizeof(line), tr("Bas:  %.23s"), short_name(chosen[1])); ui_text(13, 87, line, 245, 248, 252);
        if (!boot_splash) {
            snprintf(line, sizeof(line), tr("Audio: %.22s"), chosen[2][0] ? short_name(chosen[2]) : tr("sans musique"));
            ui_text(13, 108, line, 245, 248, 252);
        }
        ui_text(13, 129, boot_splash ? "ZIP: /Splashes/" :
                export_zip ? "Sortie: archive ZIP" : "Sortie: dossier", 24, 211, 244);
        char label[48]; theme_name(label, sizeof(label));
        snprintf(line, sizeof(line), fr ? "Nom: %.25s" : "Name: %.24s", label);
        ui_text(13, 148, line, 245, 248, 252);
        ui_text(13, 171, fr ? "Appuie sur A pour continuer" : "Press A to continue", 24, 211, 244);
        ui_footer(fr ? "Y renommer  B modifier" : "Y rename  B go back");
    } else if (phase == 9) {
        ui_text(13, 74, "Musique non valide.", 255, 213, 146);
        ui_text(13, 101, "Ne pas exporter cet audio.", 255, 255, 255);
        ui_text(13, 137, "A: creer sans musique", 24, 211, 244);
        ui_text(13, 158, "B: annuler / corriger", 245, 248, 252);
        ui_footer("START quitter");
    } else {
        char line[32];
        ui_text(13, 69, fr ? "Enregistrement termine" : "Saved successfully", 24, 211, 244);
        ui_text(13, 98, boot_splash ? "/Splashes/" : "/themes/", 196, 224, 238);
        snprintf(line, sizeof(line), "%.29s", export_name);
        ui_text(13, 121, line, 245, 248, 252);
        if (strlen(export_name) > 29) ui_text(13, 139, export_name+29, 245, 248, 252);
        ui_footer(fr ? "A nouvelle creation  START" : "A new creation  START exit");
    }
    if (audio_preview_state != PREVIEW_IDLE) {
        ui_box(8, 190, 304, 17, 21, 47, 74);
        ui_text(11, 190, audio_preview_state == PREVIEW_LOADING ?
                "Ouverture de l'audio" : "Preecoute en cours", 255, 235, 176);
        ui_footer(fr ? "Y ou B : arreter l'ecoute" : "Y or B: stop preview");
    } else if (message[0] && phase != 9) {
        ui_box(8, 190, 304, 17, 21, 47, 74);
        ui_text(11, 190, message, 255, 235, 176);
    }
}

static bool write_setting(const char *path, int value) {
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    bool okay = fputc(value, f) != EOF;
    if (fclose(f) != 0) okay = false;
    return okay;
}

static bool read_setting(const char *path, int *value) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    *value = fgetc(f);
    fclose(f);
    return true;
}

static bool load_language(void) {
    int saved;
    if (read_setting(LANGUAGE_PATH, &saved) && (saved == 'F' || saved == 'E')) {
        locale_set_french(saved == 'F');
        return true;
    }
    bool french = false;
    if (R_SUCCEEDED(cfguInit())) {
        u8 system_language = CFG_LANGUAGE_EN;
        if (R_SUCCEEDED(CFGU_GetSystemLanguage(&system_language)))
            french = system_language == CFG_LANGUAGE_FR;
        cfguExit();
    }
    locale_set_french(french);
    return false;
}

static void draw_language_prompt(void) {
    ui_begin("SHIELD THEME MAKER", "LANGUE / LANGUAGE");
    ui_box(8, 60, 304, 142, 10, 27, 53);
    ui_text(14, 70, locale_is_french() ? "LANGUE DETECTEE" : "DETECTED LANGUAGE", 255, 255, 255);
    ui_text(14, 98, locale_is_french() ? "FRANCAIS" : "ENGLISH", 24, 211, 244);
    ui_text(14, 130, locale_is_french() ? "A: confirmer" : "A: confirm", 255, 255, 255);
    ui_text(14, 153, locale_is_french() ? "B: changer de langue" : "B: change language", 255, 255, 255);
    ui_footer(locale_is_french() ? "START quitter" : "START exit");
    present_frame();
}

static bool confirm_language(void) {
    draw_language_prompt();
    while (aptMainLoop()) {
        hidScanInput();
        u32 keys = hidKeysDown();
        if (keys & KEY_START) return false;
        if (keys & KEY_B) { locale_set_french(!locale_is_french()); draw_language_prompt(); }
        if (keys & KEY_A) {
            write_setting(LANGUAGE_PATH, locale_is_french() ? 'F' : 'E');
            return true;
        }
        gspWaitForVBlank();
    }
    return false;
}

static void draw_guide(unsigned page, bool mandatory) {
    static const char *fr_title[GUIDE_PAGES] = {
        "BIENVENUE", "FICHIERS", "CADRAGE", "3 MODES",
        "MUSIQUE", "BOUCLE AUDIO", "SORTIE", "CREATION",
        "BOOT SPLASH", "CREDITS", "CREDITS", "CREDITS"
    };
    static const char *en_title[GUIDE_PAGES] = {
        "WELCOME", "FILES", "CROPPING", "3 MODES",
        "MUSIC", "AUDIO LOOP", "OUTPUT", "CREATE",
        "BOOT SPLASH", "CREDITS", "CREDITS", "CREDITS"
    };
    static const char *fr[GUIDE_PAGES][7] = {
        {"Cree un theme sur ta 3DS.", "Il faut 2 images: haut et bas.",
         "La musique est facultative.", "Rien ne s'installe tout seul.",
         "A: avancer; B: revenir.", "START: quitter l'app.",
         "SELECT: revoir ce guide."},
        {"Images a la racine ou dans", "un dossier: les 2 marchent.",
         "Haut/Bas: choisir une ligne.", "A: ouvrir dossier ou choisir.",
         "Y: voir l'image sur l'ecran", "du haut avant de choisir.",
         "D'abord HAUT, puis BAS."},
        {"Regarde l'apercu en haut.", "Le titre indique quel ecran.",
         "X ou toucher: choisir le mode.", "Croix: deplacer le cadrage.",
         "L: reculer; R: rapprocher.", "Y: centrer auto si tu veux.",
         "A: valider ce cadrage."},
        {"X change la facon de cadrer.", "REMPLIR: couvre tout l'ecran;",
         "les bords peuvent etre coupes.", "ENTIERE: garde toute l'image;",
         "zoom fixe, bandes si besoin.", "PROLONGER: repete les bords.",
         "L/R ne changent pas de mode."},
        {"Tu peux creer sans musique.", "X: passer cette etape.",
         "Sinon: MP3, OGG ou BCSTM.", "Y: extrait si lisible (20 s).",
         "A: choisir cette musique.", "Meme si elle dure 7 minutes,",
         "tu choisis juste un passage."},
        {"Haut/Bas: qualite audio.", "Gauche/Droite: pitch et vitesse.",
         "0% = vitesse originale.", "Tactile D/F: debut et fin.",
         "L/R: raccord fin-debut.", "Y: ecouter. Y/B: arreter.",
         "Retour auto au tactile."},
        {"X: ZIP ou dossier classique.", "Les deux vont dans /themes/.",
         "Y: icone = image haut/bas.", "L'icone aide a retrouver",
         "le theme dans Anemone.", "Puis Y peut nommer le theme.",
         "A: voir le resume."},
        {"Relis haut, bas et musique.", "B: corriger avant de creer.",
         "A: creer; suis la barre.", "Garde la console eveillee.",
         "Le theme reste dans /themes/.", "Applique-le avec Anemone.",
         "Les anciens themes restent."},
        {"Le splash s'affiche au boot.", "Choisis deux images, ou X",
         "pour reprendre celle du haut.", "Chaque ecran a son cadrage.",
         "A cree le ZIP dans /Splashes.", "Applique-le dans ton outil.",
         "B peut annuler la generation."},
        {"Shield-77: conception, essais", "et suivi du projet.",
         "OpenAI Codex: aide au code.", "Kame Tools (beelzy): reference",
         "pour la structure des themes.", "Anemone3DS et Themezer-3DS:",
         "installent themes et splashes."},
        {"minimp3 (lieff): MP3, CC0 1.0.", "stb (Sean Barrett et coll.):",
         "images, MIT ou domaine public.", "Tremor (Xiph.Org): decodeur",
         "Vorbis; libogg: conteneur Ogg.", "Tremor et libogg: BSD 3 clauses.",
         "Notices et liens dans le README."},
        {"Atkinson Hyperlegible: police", "du Braille Institute. OFL 1.1.",
         "devkitPro/devkitARM: compiler.", "libctru: services 3DS (zlib).",
         "Luma3DS: lecture des splashes.", "Merci aux contributeurs.",
         "Licences detaillees du depot."}
    };
    static const char *en[GUIDE_PAGES][7] = {
        {"Make a theme on your 3DS.", "Pick 2 images: top and bottom.",
         "Music is optional.", "Nothing installs by itself.",
         "A: next; B: go back.", "START: exit the app.",
         "SELECT: reopen this guide."},
        {"Images can be in SD root or", "inside any folder.",
         "Up/Down: choose a file.", "A: open folder or select.",
         "Y: see the image on top", "before you select it.",
         "First TOP, then BOTTOM."},
        {"Watch the preview on top.", "The title tells which screen.",
         "X or touch: choose a mode.", "D-pad: move the crop.",
         "L: zoom out; R: zoom in.", "Y: optional auto center.",
         "A: keep this crop."},
        {"X changes the crop mode.", "FILL: fills the screen;",
         "the edges may be cut.", "WHOLE: keeps all the image;",
         "fixed zoom, bars if needed.", "EXTEND: repeats edge pixels.",
         "L/R keep the current mode."},
        {"Music is optional.", "X: skip music.",
         "Or pick MP3, OGG or BCSTM.", "Y: hear 20 s if supported.",
         "A: choose that file.", "Even if it lasts 7 minutes,",
         "you use only one passage."},
        {"Up/Down: audio quality.", "Left/Right: pitch and speed.",
         "0% = original speed.", "Touch S/E: start and end.",
         "L/R: join the end to start.", "Y: play. Y/B: stop.",
         "Tap Reset auto to restore."},
        {"X: ZIP or folder output.", "Both go into /themes/.",
         "Y: icon from TOP or BOTTOM.", "The icon helps you find it",
         "in Anemone.", "Next step: Y names the theme.",
         "A: review your choices."},
        {"Review top, bottom, music.", "B: go back and fix a choice.",
         "A: create; watch progress.", "Keep your 3DS awake.",
         "Theme stays in /themes/.", "Apply it with Anemone.",
         "Existing themes stay safe."},
        {"A splash is shown at boot.", "Pick two images, or press X",
         "to reuse the top image.", "Crop each screen separately.",
         "A saves the ZIP in /Splashes.", "Apply it in your splash tool.",
         "B can cancel the export."},
        {"Shield-77: design, testing", "and project direction.",
         "OpenAI Codex: code assistance.", "Kame Tools (beelzy): reference",
         "for HOME theme structure.", "Anemone3DS and Themezer-3DS:",
         "theme and splash managers."},
        {"minimp3 (lieff): MP3, CC0 1.0.", "stb (Sean Barrett and others):",
         "images, MIT or public domain.", "Tremor (Xiph.Org): Vorbis",
         "decoder; libogg: Ogg container.", "Tremor and libogg: BSD 3-Clause.",
         "Notices and links in README."},
        {"Atkinson Hyperlegible font:", "Braille Institute, OFL 1.1.",
         "devkitPro/devkitARM: builds.", "libctru: 3DS services, zlib.",
         "Luma3DS: boot splash playback.", "Thanks to all contributors.",
         "See the repository for licenses."}
    };
    bool french = locale_is_french();
    char heading[32];
    snprintf(heading, sizeof(heading), "GUIDE %u/%u - %s", page + 1,
             GUIDE_PAGES, french ? fr_title[page] : en_title[page]);
    ui_begin("SHIELD THEME MAKER", heading);
    ui_box(8, 60, 304, 145, 10, 27, 53);
    for (unsigned i = 0; i < 7; ++i) {
        const char *line = french ? fr[page][i] : en[page][i];
        bool cyan = i == 0 || (page == 3 && (i == 1 || i == 3 || i == 5));
        bool yellow = page == 2 && i == 1;
        ui_text(13, 64 + i*19, line,
                yellow ? 255 : cyan ? 101 : 245,
                yellow ? 194 : cyan ? 215 : 248,
                yellow ? 44 : cyan ? 241 : 252);
    }
    ui_box(13, 200, 294, 3, 18, 57, 78);
    ui_box(13, 200, (page + 1) * 294 / GUIDE_PAGES, 3, 24, 211, 244);
    if (!page && mandatory)
        ui_footer(french ? "A continuer  START quitter" : "A continue  START exit");
    else if (page + 1 == GUIDE_PAGES)
        ui_footer(french ? "A commencer  B precedent" : "A start  B previous");
    else
        ui_footer(french ? "A suite  B precedent  START" :
                           "A next  B previous  START");
    present_frame();
}

static bool show_guide_from(bool mandatory, unsigned first_page) {
    unsigned page = first_page;
    draw_guide(page, mandatory);
    while (aptMainLoop()) {
        hidScanInput();
        u32 keys = hidKeysDown();
        if (keys & KEY_START) return false;
        if (keys & KEY_B) {
            if (page > first_page) { --page; draw_guide(page, mandatory); }
            else if (!mandatory) return true;
        }
        if (keys & KEY_A) {
            if (page + 1 < GUIDE_PAGES) { ++page; draw_guide(page, mandatory); }
            else { if (!first_page) write_setting(GUIDE_PATH, GUIDE_VERSION); return true; }
        }
        gspWaitForVBlank();
    }
    return false;
}

static bool show_guide(bool mandatory) { return show_guide_from(mandatory, 0); }

static void draw_language_settings(int selected) {
    ui_begin("SHIELD THEME MAKER", "LANGUE / LANGUAGE");
    ui_box(8, 60, 304, 143, 10, 27, 53);
    if (selected == 0) ui_box(11, 85, 298, 27, 16, 96, 130);
    if (selected == 1) ui_box(11, 123, 298, 27, 16, 96, 130);
    ui_text(17, 89, "FRANCAIS", 245, 248, 252);
    ui_text(17, 127, "ENGLISH", 245, 248, 252);
    ui_footer(locale_is_french() ? "HAUT/BAS choisir  A valider  B" :
                                   "UP/DOWN choose  A confirm  B");
    present_frame();
}

static bool show_language_settings(void) {
    int selected = locale_is_french() ? 0 : 1;
    draw_language_settings(selected);
    while (aptMainLoop()) {
        hidScanInput();
        u32 keys = hidKeysDown();
        if (keys & KEY_START) return false;
        if (keys & (KEY_B | KEY_SELECT)) return true;
        if (keys & (KEY_UP | KEY_DOWN)) { selected ^= 1; draw_language_settings(selected); }
        if (keys & KEY_A) {
            locale_set_french(selected == 0);
            write_setting(LANGUAGE_PATH, selected == 0 ? 'F' : 'E');
            return show_guide(false);
        }
        gspWaitForVBlank();
    }
    return false;
}

static void draw_options(int selected) {
    ui_begin("SHIELD THEME MAKER", "OPTIONS");
    ui_box(8, 60, 304, 143, 10, 27, 53);
    ui_box(11, 75 + selected*34, 298, 27, 16, 96, 130);
    ui_text(17, 79, locale_is_french() ? "LANGUE" : "LANGUAGE", 245, 248, 252);
    ui_text(17, 113, "GUIDE", 245, 248, 252);
    ui_text(17, 147, "CREDITS", 245, 248, 252);
    ui_footer(locale_is_french() ? "HAUT/BAS choisir  A ouvrir  B" :
                                   "UP/DOWN choose  A open  B");
    present_frame();
}

static bool show_options(void) {
    int selected = 0;
    draw_options(selected);
    while (aptMainLoop()) {
        hidScanInput();
        u32 keys = hidKeysDown();
        if (keys & KEY_START) return false;
        if (keys & (KEY_B | KEY_SELECT)) return true;
        if (keys & KEY_UP) { selected = (selected+2)%3; draw_options(selected); }
        if (keys & KEY_DOWN) { selected = (selected+1)%3; draw_options(selected); }
        if (keys & KEY_A) {
            if (selected == 0) {
                if (!show_language_settings()) return false;
            } else if (!show_guide_from(false, selected == 2 ? GUIDE_PAGES-3 : 0)) return false;
            draw_options(selected);
        }
        gspWaitForVBlank();
    }
    return false;
}

static u32 repeat_browser_direction(u32 pressed, u32 held) {
    static u32 previous;
    static u64 started, repeated;
    u32 direction = held & (KEY_UP | KEY_DOWN);
    if (direction == (KEY_UP | KEY_DOWN)) direction = 0;
    u64 now = osGetTime();
    if (direction != previous) {
        previous = direction;
        started = repeated = now;
        return pressed;
    }
    if (direction && now - started >= 600) {
        u64 delay = now - started >= 1500 ? 45 : 135;
        if (now - repeated >= delay) {
            repeated = now;
            return pressed | direction;
        }
    }
    return pressed;
}

static u32 repeat_crop_direction(u32 pressed, u32 held) {
    static u32 previous;
    static u64 started, repeated;
    u32 direction = held & (KEY_UP | KEY_DOWN | KEY_LEFT | KEY_RIGHT | KEY_L | KEY_R);
    if (direction && (direction & (direction - 1))) direction = 0;
    u64 now = osGetTime();
    if (direction != previous) {
        previous = direction;
        started = repeated = now;
        return pressed;
    }
    if (direction && now - started >= 500 && now - repeated >= 110) {
        repeated = now;
        return pressed | direction;
    }
    return pressed;
}

int main(void) {
    gfxInitDefault();
    if (R_SUCCEEDED(APT_CheckNew3DS(&new3ds)) && new3ds) osSetSpeedupEnable(true);
    gfxSetScreenFormat(GFX_TOP, GSP_BGR8_OES);
    gfxSetScreenFormat(GFX_BOTTOM, GSP_BGR8_OES);
    gfxSetDoubleBuffering(GFX_TOP, false);
    gfxSetDoubleBuffering(GFX_BOTTOM, true);
    if (romfsInit() != 0 || !ui_init()) {
        gfxSetScreenFormat(GFX_BOTTOM, GSP_RGB565_OES);
        consoleInit(GFX_BOTTOM, NULL);
        printf("Ressources de l'application indisponibles.\nSTART pour quitter.");
        while (aptMainLoop()) { hidScanInput(); if (hidKeysDown() & KEY_START) break; gspWaitForVBlank(); }
        ui_shutdown(); romfsExit(); gfxExit(); return 1;
    }
    show_splash();
    DIR *sd = opendir("sdmc:/");
    if (!sd) {
        ui_begin("SHIELD THEME MAKER", "CARTE SD ABSENTE");
        ui_text(12, 90, "Carte SD indisponible", 255, 255, 255);
        ui_footer("START quitter");
        present_frame();
        while (aptMainLoop()) { hidScanInput(); if (hidKeysDown() & KEY_START) break; gspWaitForVBlank(); }
        ui_shutdown(); romfsExit(); gfxExit(); return 1;
    }
    closedir(sd);
    mkdir("sdmc:/3ds", 0777);
    mkdir("sdmc:/3ds/ShieldThemeMaker", 0777);
    mkdir("sdmc:/3ds/ShieldThemeMaker/input", 0777);
    bool language_saved = load_language();
    int guide_seen = 0;
    if ((!language_saved && !confirm_language()) ||
        ((!read_setting(GUIDE_PATH, &guide_seen) || guide_seen != GUIDE_VERSION) && !show_guide(true))) {
        ui_shutdown(); romfsExit(); gfxExit(); return 0;
    }
    bool candidate_available = false;
    for (int attempt = 0; attempt < 100; ++attempt) {
        snprintf(candidate_path, sizeof(candidate_path),
                 "sdmc:/3ds/ShieldThemeMaker/.preview-%llu-%d.bcstm",
                 (unsigned long long)osGetTime(), attempt);
        if (access(candidate_path, F_OK) != 0) { candidate_available = true; break; }
    }
    if (!candidate_available) candidate_path[0] = 0;
    LoopTouch loop_touch = LOOP_TOUCH_NONE;
    phase = MODE_CHOICE;
    draw_ui(); present_frame();
    while (aptMainLoop()) {
        hidScanInput(); u32 keys = hidKeysDown();
        if (keys & KEY_START) break;
        if (keys & KEY_SELECT) {
            loop_touch = LOOP_TOUCH_NONE;
            if (!show_options()) break;
            draw_ui(); present_frame();
            continue;
        }
        bool redraw = false;
        int previous_phase = phase;
        if (phase == MODE_CHOICE) {
            if (keys & (KEY_UP | KEY_DOWN)) { mode_choice_splash = !mode_choice_splash; redraw = true; }
            if (keys & KEY_A) {
                if (boot_splash != mode_choice_splash) {
                    memset(chosen, 0, sizeof(chosen));
                    memset(chosen_w, 0, sizeof(chosen_w));
                    memset(chosen_h, 0, sizeof(chosen_h));
                    custom_theme_name[0] = 0;
                    candidate_ready = false;
                    strcpy(audio_directory, "sdmc:/");
                    strcpy(image_directory, "sdmc:/");
                }
                boot_splash = mode_choice_splash;
                browse_image(0);
                message[0] = 0;
                redraw = true;
            }
        } else if (phase < 3) {
            keys = repeat_browser_direction(keys, hidKeysHeld());
            int prior_cursor = cursor;
            if ((keys & KEY_UP) && cursor > 0) { cursor--; if (cursor < scroll) scroll = cursor; redraw = true; }
            if ((keys & KEY_DOWN) && cursor + 1 < count) { cursor++; if (cursor >= scroll + 5) scroll = cursor - 4; redraw = true; }
            if (cursor != prior_cursor || (keys & KEY_B)) {
                message[0] = 0;
                if (preview_pixels) { clear_preview(); show_splash(); }
            }
            if (keys & KEY_B) { parent_directory(); redraw = true; }
            else if ((keys & KEY_R) && phase == 2) {
                DIR *shortcut = opendir("sdmc:/download audio");
                if (shortcut) {
                    closedir(shortcut);
                    strcpy(cwd, "sdmc:/download audio");
                    scan_directory();
                    message[0] = 0;
                } else strcpy(message, "Dossier download audio absent");
                redraw = true;
            }
            else if ((keys & KEY_X) && phase == 0 && !boot_splash) {
                if (automatic_pair() && chosen[2][0] && !ends_with(chosen[2], ".bcstm")) {
                    if (!probe_music(chosen[2], &audio_info)) chosen[2][0] = 0;
                    else {
                        reset_audio_passage(true);
                    }
                }
                redraw = true;
            }
            else if ((keys & KEY_X) && phase == 1 && boot_splash) {
                remember_browse_directory();
                select_image(1, chosen[0], chosen_w[0], chosen_h[0]);
                clear_preview(); phase = 3; message[0] = 0; redraw = true;
            }
            else if ((keys & KEY_X) && phase == 2) {
                remember_browse_directory(); chosen[2][0] = 0; phase = 3; redraw = true;
            }
            else if ((keys & KEY_Y) && phase < 2 && count && !entries[cursor].directory) {
                char path[PATH_SIZE]; int width, height;
                if (full_path(path, sizeof(path), entries[cursor].name) &&
                    image_info(path, &width, &height) && show_top(path, phase == 0 ? 400 : 320, phase))
                    strcpy(message, "A pour choisir cette image");
                else strcpy(message, "Apercu impossible");
                redraw = true;
            }
            else if ((keys & KEY_Y) && phase == 2 && count && !entries[cursor].directory) {
                char path[PATH_SIZE];
                if (!full_path(path, sizeof(path), entries[cursor].name)) {
                    strcpy(message, "Chemin trop long");
                } else if (ends_with(path, ".bcstm")) {
                    show_audio_preview(PREVIEW_LOADING);
                    bool cancelled = false;
                    bool played = audio_preview_bcstm(path, preview_progress, &cancelled);
                    finish_audio_preview(played, cancelled, "Fin de l'extrait");
                } else {
                    show_audio_preview(PREVIEW_LOADING);
                    bool cancelled = false;
                    bool played = audio_preview_source(path, 0, 20000, 0, false,
                                                       audio_quality, AUDIO_SPEED_NORMAL,
                                                       preview_progress, &cancelled);
                    finish_audio_preview(played, cancelled, "Fin de l'extrait");
                }
                redraw = true;
            }
            else if ((keys & KEY_A) && count) {
                if (entries[cursor].directory) enter_directory(entries[cursor].name);
                else {
                    char path[PATH_SIZE]; int width, height;
                    AudioInfo picked_audio = {0};
                    if (!full_path(path, sizeof(path), entries[cursor].name)) strcpy(message, "Chemin trop long");
                    else if (phase < 2 && !image_info(path, &width, &height))
                        strcpy(message, "Image invalide ou trop grande");
                    else if (phase == 2 && ends_with(path, ".bcstm") && !valid_bgm(path))
                        strcpy(message, "BCSTM invalide ou trop grand");
                    else if (phase == 2 && !ends_with(path, ".bcstm") && !probe_music(path, &picked_audio))
                        strcpy(message, audio_read_message(picked_audio.error));
                    else {
                        remember_browse_directory();
                        if (phase < 2) select_image(phase, path, width, height);
                        else {
                            bool changed_audio = strcmp(chosen[2], path) != 0 ||
                                                 audio_info.duration_ms != picked_audio.duration_ms;
                            strcpy(chosen[2], path);
                            if (changed_audio) {
                                audio_info = picked_audio;
                                if (picked_audio.duration_ms) reset_audio_passage(true);
                                else candidate_ready = false;
                            }
                        }
                        int old_phase = phase;
                        clear_preview(); show_splash();
                        if (old_phase == 1 && !boot_splash) browse_audio();
                        else if (old_phase == 1) phase = 3;
                        else if (old_phase == 0) { phase = 1; cursor = scroll = 0; }
                        else phase = 3;
                        message[0] = 0;
                    }
                }
                redraw = true;
            }
        } else if (phase == 3 || phase == 4) {
            u32 held = hidKeysHeld();
            keys = repeat_crop_direction(keys, held);
            if (keys & KEY_B) {
                crop_touch = false;
                clear_preview();
                if (phase == 3 && boot_splash) browse_image(1);
                else if (phase == 3) browse_audio();
                else phase = 3;
                if (phase < 3) show_splash();
                message[0] = 0;
                redraw = true;
            } else if (keys & KEY_A) {
                if (preview_target != phase-3 || !preview_pixels) {
                    strcpy(message, "Apercu impossible");
                } else {
                    crop_touch = false;
                    clear_preview();
                    phase = phase == 3 ? 4 : boot_splash ? 7 :
                            (chosen[2][0] && !ends_with(chosen[2], ".bcstm") ? 5 : 6);
                    if (phase != 4) show_splash();
                    message[0] = 0;
                }
                redraw = true;
            } else if (update_crop_controls(phase-3, keys, held)) {
                if (!preview_selected()) strcpy(message, "Apercu impossible");
                else message[0] = 0;
                redraw = true;
            }
        } else if (phase == 5 && (keys & KEY_B)) {
            loop_touch = LOOP_TOUCH_NONE;
            phase = 4;
            message[0] = 0;
            redraw = true;
        } else if (phase == 5) {
            bool changed = false;
            if (keys & (KEY_LEFT | KEY_RIGHT)) {
                unsigned previous = audio_speed;
                if ((keys & KEY_LEFT) && audio_speed > AUDIO_SPEED_MIN) audio_speed -= AUDIO_SPEED_STEP;
                if ((keys & KEY_RIGHT) && audio_speed < AUDIO_SPEED_MAX) audio_speed += AUDIO_SPEED_STEP;
                changed = previous != audio_speed;
            }
            if (keys & (KEY_UP | KEY_DOWN)) {
                unsigned previous = audio_quality;
                if ((keys & KEY_DOWN) && audio_quality > 0) --audio_quality;
                if ((keys & KEY_UP) && audio_quality + 1 < AUDIO_QUALITY_COUNT)
                    ++audio_quality;
                if (previous != audio_quality) {
                    if (!custom_loop) {
                        uint32_t limit = audio_max_ms();
                        loop_end_ms = audio_info.duration_ms < limit ? audio_info.duration_ms : limit;
                    }
                    changed = true;
                }
            }
            if ((keys & KEY_TOUCH) && audio_info.duration_ms) {
                touchPosition touch;
                hidTouchRead(&touch);
                if (touch.px >= 13 && touch.px <= 308 && touch.py >= 58 && touch.py <= 77) {
                    audio_quality = (audio_quality + 1) % AUDIO_QUALITY_COUNT;
                    if (!custom_loop) {
                        uint32_t limit = audio_max_ms();
                        loop_end_ms = audio_info.duration_ms < limit ? audio_info.duration_ms : limit;
                    }
                    changed = true;
                }
            }
            if (update_loop_touch(&loop_touch, keys, hidKeysHeld())) changed = true;
            if ((keys & KEY_L) && fade_ms >= 100) { fade_ms -= 100; changed = true; }
            if ((keys & KEY_R) && fade_ms < 1000) { fade_ms += 100; changed = true; }
            if (changed) { candidate_ready = false; if (candidate_path[0]) remove(candidate_path); redraw = true; }
            if (keys & KEY_Y) {
                loop_touch = LOOP_TOUCH_NONE;
                show_audio_preview(PREVIEW_LOADING);
                bool cancelled = false;
                bool played = audio_preview_source(chosen[2], loop_start_ms, audio_passage_end(),
                                                   fade_ms, true, audio_quality, audio_speed,
                                                   preview_progress, &cancelled);
                finish_audio_preview(played, cancelled, "Fin de l'extrait");
                redraw = true;
            } else if (keys & KEY_A) { loop_touch = LOOP_TOUCH_NONE; phase = 6; redraw = true; }
        } else if (phase == 6) {
            if (keys & KEY_B) { phase = chosen[2][0] && !ends_with(chosen[2], ".bcstm") ? 5 : 4; redraw = true; }
            if (keys & KEY_X) { export_zip = !export_zip; redraw = true; }
            if (keys & KEY_Y) { icon_from_bottom = !icon_from_bottom; redraw = true; }
            if (keys & KEY_A) { phase = 7; redraw = true; }
        } else if (phase == 7) {
            if (keys & KEY_B) { phase = boot_splash ? 4 : 6; message[0] = 0; redraw = true; }
            else if (keys & KEY_Y) {
                SwkbdState keyboard;
                char entered[48] = {0};
                swkbdInit(&keyboard, SWKBD_TYPE_NORMAL, 2, 28);
                swkbdSetHintText(&keyboard, locale_is_french() ? "Nom (lettres/chiffres)" : "Name (letters/digits)");
                swkbdSetValidation(&keyboard, SWKBD_NOTEMPTY_NOTBLANK, 0, 0);
                if (swkbdInputText(&keyboard, entered, sizeof(entered)) == SWKBD_BUTTON_CONFIRM) {
                    snprintf(custom_theme_name, sizeof(custom_theme_name), "%s", entered);
                    redraw = true;
                }
            }
            else if (keys & KEY_A) {
                clear_preview();
                message[0] = 0;
                draw_waiting("Verification", -1, false); ui_top_notice("Verification"); present_frame();
                if (boot_splash ? generate_splash() : generate_theme()) phase = 8;
                else if (!boot_splash && audio_failed_prompt) phase = 9;
                show_splash();
                redraw = true;
            }
        } else if (phase == 9) {
            if (keys & KEY_B) { phase = 7; redraw = true; }
            if (keys & KEY_A) {
                chosen[2][0] = 0; candidate_ready = false;
                if (candidate_path[0]) remove(candidate_path);
                message[0] = 0;
                draw_waiting("Verification", -1, false); ui_top_notice("Verification"); present_frame();
                if (generate_theme()) phase = 8;
                else phase = 7;
                show_splash();
                redraw = true;
            }
        } else if (phase == 8 && (keys & KEY_A)) {
            clear_preview(); memset(chosen, 0, sizeof(chosen)); phase = MODE_CHOICE;
            custom_theme_name[0] = 0;
            reset_crops(0); reset_crops(1);
            custom_loop = export_zip = icon_from_bottom = candidate_ready = false;
            if (candidate_path[0]) remove(candidate_path);
            strcpy(cwd, "sdmc:/"); strcpy(image_directory, cwd); strcpy(audio_directory, cwd);
            count = cursor = scroll = date_index = date_done = date_total = 0;
            message[0] = 0;
            show_splash(); redraw = true;
        }
        if ((phase == 3 || phase == 4) && phase != previous_phase) {
            edit_target = phase - 3;
            if (!preview_selected()) strcpy(message, "Apercu impossible");
            redraw = true;
        }
        if (phase >= 0 && !(hidKeysHeld() & (KEY_UP | KEY_DOWN)) && update_file_dates()) redraw = true;
        if (redraw) { draw_ui(); present_frame(); }
        else gspWaitForVBlank();
    }
    clear_preview();
    if (candidate_path[0]) remove(candidate_path);
    ui_shutdown(); romfsExit(); gfxExit();
    return 0;
}
