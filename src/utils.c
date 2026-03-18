#define _POSIX_C_SOURCE 200809L

#include "utils.h"
#include <stdarg.h>

char *get_timestamp(void) {
    static char timestamp[TIMESTAMP_LEN];
    time_t now = time(NULL);
    struct tm *tm_info = localtime(&now);
    
    if (tm_info == NULL) {
        return "Unknown time";
    }
    
    strftime(timestamp, TIMESTAMP_LEN, "%Y-%m-%d %H:%M:%S", tm_info);
    return timestamp;
}

int is_directory(const char *path) {
    struct stat statbuf;
    if (stat(path, &statbuf) == -1) {
        return 0;
    }
    return S_ISDIR(statbuf.st_mode);
}

int create_directory(const char *path) {
    if (mkdir(path, 0755) == -1) {
        if (errno != EEXIST) {
            perror("mkdir");
            return -1;
        }
    }
    return 0;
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
