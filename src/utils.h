#ifndef UTILS_H
#define UTILS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <time.h>

#define MAX_PATH_LEN 4096
#define TIMESTAMP_LEN 32

/* Format a time as "YYYY-MM-DD HH:MM:SS" in local time (thread-safe). */
void format_timestamp(time_t t, char *buf, size_t len);

/* 1 if path is a directory (follows symlinks), 0 otherwise. */
int is_directory(const char *path);

/* Create a directory and all missing parents. 0 on success, -1 on error. */
int mkdir_p(const char *path, mode_t mode);

/* Join dir and name with a '/'. 0 on success, -1 if the result would not fit. */
int path_join(char *out, size_t out_len, const char *dir, const char *name);

/* 1 if path equals dir or lies underneath it (both must be absolute and normalised). */
int path_is_within(const char *path, const char *dir);

/* Turn a possibly relative, possibly non-existent path into an absolute one.
 * Symlinks are resolved where the path (or its parent directory) exists. */
int make_absolute(const char *path, char *out, size_t out_len);

/* Copy a NUL-terminated string, failing instead of truncating. */
int copy_string(char *out, size_t out_len, const char *in);

/* 64-bit FNV-1a hash, used to give each original path a stable short id. */
uint64_t fnv1a64(const char *s);

void *safe_malloc(size_t size);
void *safe_realloc(void *ptr, size_t size);
char *safe_strdup(const char *s);
int file_exists(const char *path);
off_t get_file_size(const char *path);

/* Copy a name for display, with control characters (e.g. a line break in a
 * file name) shown as \n, \t, \r or \xNN. Truncates to fit; returns out. */
const char *display_name(const char *in, char *out, size_t len);

/* true if s contains a control character (0x01-0x1f or 0x7f). */
bool has_control_chars(const char *s);

#endif /* UTILS_H */
