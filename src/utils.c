#define _GNU_SOURCE

#include "utils.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

void format_timestamp(time_t t, char *buf, size_t len) {
    struct tm tm_info;
    if (localtime_r(&t, &tm_info) == NULL ||
        strftime(buf, len, "%Y-%m-%d %H:%M:%S", &tm_info) == 0) {
        snprintf(buf, len, "unknown-time");
    }
}

int is_directory(const char *path) {
    struct stat statbuf;
    if (stat(path, &statbuf) == -1) {
        return 0;
    }
    return S_ISDIR(statbuf.st_mode);
}

int mkdir_p(const char *path, mode_t mode) {
    char tmp[MAX_PATH_LEN];
    if (copy_string(tmp, sizeof(tmp), path) != 0) {
        errno = ENAMETOOLONG;
        return -1;
    }

    for (char *p = tmp + 1; *p != '\0'; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, mode) == -1 && errno != EEXIST) {
                return -1;
            }
            *p = '/';
        }
    }
    if (mkdir(tmp, mode) == -1 && errno != EEXIST) {
        return -1;
    }
    if (!is_directory(tmp)) {
        errno = ENOTDIR;
        return -1;
    }
    return 0;
}

int path_join(char *out, size_t out_len, const char *dir, const char *name) {
    size_t dlen = strlen(dir);
    const char *sep = (dlen > 0 && dir[dlen - 1] == '/') ? "" : "/";
    int n = snprintf(out, out_len, "%s%s%s", dir, sep, name);
    if (n < 0 || (size_t)n >= out_len) {
        return -1;
    }
    return 0;
}

int path_is_within(const char *path, const char *dir) {
    size_t n = strlen(dir);
    if (n == 1 && dir[0] == '/') {
        return path[0] == '/';
    }
    if (strncmp(path, dir, n) != 0) {
        return 0;
    }
    return path[n] == '\0' || path[n] == '/';
}

int make_absolute(const char *path, char *out, size_t out_len) {
    char resolved[PATH_MAX];

    if (realpath(path, resolved) != NULL) {
        return copy_string(out, out_len, resolved);
    }

    /* The path may not exist (a deleted file, or a whole deleted folder tree):
     * resolve the deepest ancestor that exists and append the missing part.
     * Missing components cannot be symlinks, so "." and ".." among them are
     * handled lexically. */
    char tmp[MAX_PATH_LEN];
    if (path[0] == '/') {
        if (copy_string(tmp, sizeof(tmp), path) != 0) {
            return -1;
        }
    } else {
        char cwd[MAX_PATH_LEN];
        if (getcwd(cwd, sizeof(cwd)) == NULL || path_join(tmp, sizeof(tmp), cwd, path) != 0) {
            return -1;
        }
    }

    char prefix[MAX_PATH_LEN];
    const char *rest = NULL;
    size_t cut = strlen(tmp);
    for (;;) {
        while (cut > 0 && tmp[cut - 1] != '/') {
            cut--;
        }
        if (cut == 0) {
            return -1;
        }
        size_t plen = (cut == 1) ? 1 : cut - 1;   /* keep "/" for the root */
        memcpy(prefix, tmp, plen);
        prefix[plen] = '\0';
        if (realpath(prefix, resolved) != NULL) {
            rest = tmp + cut;
            break;
        }
        if (cut == 1) {
            return -1;
        }
        cut--;
    }

    if (copy_string(out, out_len, resolved) != 0) {
        return -1;
    }
    char rest_copy[MAX_PATH_LEN];
    if (copy_string(rest_copy, sizeof(rest_copy), rest) != 0) {
        return -1;
    }
    char *save = NULL;
    for (char *c = strtok_r(rest_copy, "/", &save); c != NULL; c = strtok_r(NULL, "/", &save)) {
        if (strcmp(c, ".") == 0) {
            continue;
        }
        if (strcmp(c, "..") == 0) {
            char *slash = strrchr(out, '/');
            if (slash != NULL) {
                slash[slash == out ? 1 : 0] = '\0';
            }
            continue;
        }
        char joined[MAX_PATH_LEN];
        if (path_join(joined, sizeof(joined), out, c) != 0 || copy_string(out, out_len, joined) != 0) {
            return -1;
        }
    }
    return 0;
}

int copy_string(char *out, size_t out_len, const char *in) {
    size_t n = strlen(in);
    if (n >= out_len) {
        return -1;
    }
    memcpy(out, in, n + 1);
    return 0;
}

uint64_t fnv1a64(const char *s) {
    uint64_t h = 1469598103934665603ULL;
    for (; *s != '\0'; s++) {
        h ^= (unsigned char)*s;
        h *= 1099511628211ULL;
    }
    return h;
}

void *safe_malloc(size_t size) {
    void *ptr = malloc(size);
    if (ptr == NULL) {
        fprintf(stderr, "Fatal: malloc failed for %zu bytes\n", size);
        exit(EXIT_FAILURE);
    }
    return ptr;
}

void *safe_realloc(void *ptr, size_t size) {
    void *new_ptr = realloc(ptr, size);
    if (new_ptr == NULL) {
        fprintf(stderr, "Fatal: realloc failed for %zu bytes\n", size);
        free(ptr);
        exit(EXIT_FAILURE);
    }
    return new_ptr;
}

char *safe_strdup(const char *s) {
    if (s == NULL) {
        return NULL;
    }
    char *dup = strdup(s);
    if (dup == NULL) {
        fprintf(stderr, "Fatal: strdup failed\n");
        exit(EXIT_FAILURE);
    }
    return dup;
}

int file_exists(const char *path) {
    return access(path, F_OK) == 0;
}

off_t get_file_size(const char *path) {
    struct stat statbuf;
    if (stat(path, &statbuf) == -1) {
        return -1;
    }
    return statbuf.st_size;
}

const char *display_name(const char *in, char *out, size_t len) {
    static const char hex[] = "0123456789abcdef";
    if (len == 0) return out;
    size_t o = 0;
    for (const unsigned char *p = (const unsigned char *)in; *p; p++) {
        char esc[5];
        size_t n;
        if (*p == '\n')      { memcpy(esc, "\\n", 2); n = 2; }
        else if (*p == '\t') { memcpy(esc, "\\t", 2); n = 2; }
        else if (*p == '\r') { memcpy(esc, "\\r", 2); n = 2; }
        else if (*p < 0x20 || *p == 0x7f) {
            esc[0] = '\\'; esc[1] = 'x'; esc[2] = hex[*p >> 4]; esc[3] = hex[*p & 15]; n = 4;
        } else { esc[0] = (char)*p; n = 1; }
        if (o + n >= len) break;
        memcpy(out + o, esc, n);
        o += n;
    }
    out[o] = '\0';
    return out;
}

bool has_control_chars(const char *s) {
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p < 0x20 || *p == 0x7f) return true;
    }
    return false;
}
