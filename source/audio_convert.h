#ifndef SHIELD_AUDIO_CONVERT_H
#define SHIELD_AUDIO_CONVERT_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

typedef enum {
    AUDIO_READ_OK, AUDIO_READ_IO, AUDIO_READ_MEMORY, AUDIO_READ_FORMAT, AUDIO_READ_SHORT
} AudioReadError;

typedef struct {
    uint32_t duration_ms;
    bool approximate;
    AudioReadError error;
} AudioInfo;

#define AUDIO_QUALITY_COUNT 7
#define AUDIO_SPEED_MIN 250u
#define AUDIO_SPEED_NORMAL 1000u
#define AUDIO_SPEED_MAX 2000u
#define AUDIO_SPEED_STEP 25u
typedef struct {
    uint32_t rate, max_ms;
} AudioProfile;
AudioProfile audio_profile(unsigned quality);
uint32_t audio_bcstm_size(uint32_t frames);
unsigned audio_preferred_quality(uint32_t duration_ms, unsigned fallback);
uint32_t audio_source_max_ms(unsigned quality, unsigned speed);

#ifdef SHIELD_HOST_LAB
bool audio_lab_convert(const char *source, const char *destination,
                       uint32_t start_ms, uint32_t end_ms, uint32_t fade_ms,
                       bool automatic, unsigned quality, unsigned speed, bool legacy,
                       bool (*cancel)(void *), void *context);
bool audio_lab_preview(const char *source, uint32_t start_ms, uint32_t end_ms,
                       unsigned speed, bool repeat,
                       bool (*submit)(const int16_t *, size_t, void *),
                       void *context, bool *cancelled);
#endif

bool audio_probe(const char *source, AudioInfo *info);
/* Convert only [start_ms,end_ms], limited by the selected quality profile, with an optional
   crossfade baked into the PCM data. All output is validated before success. */
bool convert_audio_to_bcstm(const char *source, const char *destination,
                            uint32_t start_ms, uint32_t end_ms, uint32_t fade_ms,
                            bool automatic, unsigned quality, unsigned speed,
                            void (*progress)(unsigned percent), bool *cancelled);
/* Play up to twenty seconds of a PCM BCSTM without decoding the whole file. */
bool audio_preview_bcstm(const char *path, void (*progress)(unsigned percent),
                         bool *cancelled);
/* Stream the selected passage without writing BCSTM. The loop mode applies
   the selected crossfade; Y or B stops playback. */
bool audio_preview_source(const char *source, uint32_t start_ms, uint32_t end_ms,
                          uint32_t fade_ms, bool repeat, unsigned quality, unsigned speed,
                          void (*progress)(unsigned percent),
                          bool *cancelled);

#endif
