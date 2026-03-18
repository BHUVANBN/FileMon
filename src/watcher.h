#ifndef WATCHER_H
#define WATCHER_H

#include <sys/inotify.h>
#include <pthread.h>
#include <stdbool.h>
#include "utils.h"
#include "logger.h"
#include "backup.h"

#define EVENT_SIZE (sizeof(struct inotify_event))
#define EVENT_BUF_LEN (1024 * (EVENT_SIZE + 16))

typedef enum {
    EVENT_CREATE = 0,
    EVENT_MODIFY,
    EVENT_DELETE,
    EVENT_MOVED_FROM,
    EVENT_MOVED_TO,
    EVENT_UNKNOWN
} filemon_event_type_t;

typedef struct {
    int inotify_fd;
    logger_t *logger;
    pthread_t watcher_thread;
    bool running;
    char watch_root[MAX_PATH_LEN];
} watcher_t;

typedef enum {
    WATCHER_SUCCESS = 0,
    WATCHER_ERROR = -1,
    WATCHER_INIT_FAILED = -2,
    WATCHER_ALREADY_RUNNING = -3,
    WATCHER_NOT_RUNNING = -4
} watcher_status_t;

const char *event_type_to_string(filemon_event_type_t type);
filemon_event_type_t mask_to_event_type(uint32_t mask);

int watcher_init(watcher_t *watcher, logger_t *logger, const char *directory);
watcher_status_t watcher_start(watcher_t *watcher);
watcher_status_t watcher_stop(watcher_t *watcher);
void watcher_destroy(watcher_t *watcher);
void *watcher_thread_func(void *arg);
int add_watch_recursive(watcher_t *watcher, const char *path);

#endif /* WATCHER_H */
