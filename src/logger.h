#ifndef LOGGER_H
#define LOGGER_H

#include <stdio.h>
#include <pthread.h>
#include <stdbool.h>
#include "utils.h"

typedef struct log_node {
    log_entry_t entry;
    struct log_node *next;
} log_node_t;

typedef struct {
    log_node_t *head;
    log_node_t *tail;
    pthread_mutex_t mutex;
    pthread_cond_t cond;
    bool shutdown;
    pthread_t worker_thread;
    FILE *log_file;
} logger_t;

typedef enum {
    LOG_ERROR = -1,
    LOG_SUCCESS = 0,
    LOG_QUEUE_FULL = 1
} log_status_t;

int logger_init(logger_t *logger, const char *log_file_path);
int logger_log_event(logger_t *logger, const log_entry_t *entry);
void logger_destroy(logger_t *logger);
void *logger_worker_thread(void *arg);

#endif /* LOGGER_H */
