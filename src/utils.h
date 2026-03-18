#ifndef UTILS_H
#define UTILS_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <errno.h>

#define MAX_PATH_LEN 4096
#define MAX_FILENAME_LEN 256
#define TIMESTAMP_LEN 64

typedef struct {
    char timestamp[TIMESTAMP_LEN];
    pid_t pid;
    uid_t uid;
    const char *event_type;
    const char *file_path;
} log_entry_t;

char *get_timestamp(void);
int is_directory(const char *path);
int create_directory(const char *path);
void *safe_malloc(size_t size);
void *safe_realloc(void *ptr, size_t size);
char *safe_strdup(const char *s);
int file_exists(const char *path);
off_t get_file_size(const char *path);

#endif /* UTILS_H */
