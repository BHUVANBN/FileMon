#ifndef LOGGER_H
#define LOGGER_H

#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <sys/types.h>

/* Lines waiting to be written. Beyond this, lines are dropped (and counted)
 * rather than letting memory grow without bound. */
#define LOGGER_MAX_QUEUE 10000

typedef struct {
    bool json;                        /* one JSON object per line instead of text */
    unsigned long long max_size;      /* rotate when the file grows past this, 0 = never */
    unsigned keep;                    /* rotated files kept: filemon.log.1 ... .N */
    bool echo_stdout;                 /* also print lines to the terminal */
} logger_options_t;

/* One log record. Only event and path are required. */
typedef struct {
    const char *event;
    const char *path;
    const char *detail;               /* free text, may be NULL */
    const char *backup;               /* backup name, may be NULL */
    pid_t pid;                        /* process that caused it, 0 = unknown */
    long uid;                         /* -1 = unknown */
    const char *process;              /* program name, may be NULL */
} log_record_t;

typedef struct log_node {
    char *line;
    struct log_node *next;
} log_node_t;

typedef struct {
    log_node_t *head;
    log_node_t *tail;
    size_t queued;
    unsigned long dropped;
    pthread_mutex_t mutex;
    pthread_cond_t cond;
    bool shutdown;
    pthread_t worker_thread;
    FILE *log_file;
    char path[4096];
    unsigned long long size;
    logger_options_t opts;
} logger_t;

typedef enum {
    LOG_ERROR = -1,
    LOG_SUCCESS = 0,
    LOG_QUEUE_FULL = 1
} log_status_t;

int logger_init(logger_t *logger, const char *log_file_path, const logger_options_t *opts);

/* Queue a record. Never blocks on disk I/O; safe from any thread. */
int logger_write(logger_t *logger, const log_record_t *rec);

/* Shorthand for a record with only event, path and detail. */
int logger_log(logger_t *logger, const char *event, const char *path, const char *detail);

/* Write everything still queued, stop the writer thread, close the file. */
void logger_destroy(logger_t *logger);

#endif /* LOGGER_H */
