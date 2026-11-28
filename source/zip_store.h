#ifndef SHIELD_ZIP_STORE_H
#define SHIELD_ZIP_STORE_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Root-level, stored ZIP entries. Source data is already compressed. */
bool zip_store_files(const char *destination, const char *directory,
                     const char *const *names, size_t count);
bool zip_verify(const char *path, const char *const *names, size_t count);
typedef bool (*ZipProgress)(uint64_t done, uint64_t total, const char *entry, void *context);
/* A non-NULL source for an entry bypasses the staging folder for that file. */
bool zip_store_progress(const char *destination, const char *directory,
                        const char *const *names, const char *const *sources,
                        size_t count, ZipProgress progress, void *context);
bool zip_verify_progress(const char *path, const char *const *names, size_t count,
                         ZipProgress progress, void *context);
#endif
