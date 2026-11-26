#ifndef PROCWATCH_H
#define PROCWATCH_H

#include <stdbool.h>
#include <sys/types.h>
#include "utils.h"

/*
 * Optional process tracking with fanotify (requires root / CAP_SYS_ADMIN).
 *
 * inotify can say *what* changed but not *who* changed it. fanotify reports
 * the PID of the process that wrote a file, so in this mode FileMon takes
 * "file was written and closed" events from fanotify instead of inotify, and
 * the log shows e.g. "by vim (pid 4242, uid 1000)".
 */

typedef struct {
    bool overflow;               /* events were lost; other fields unused */
    char path[MAX_PATH_LEN];
    pid_t pid;
    long uid;                    /* -1 if the process already exited */
    char comm[64];               /* program name, "" if it already exited */
} proc_event_t;

typedef struct {
    int fd;
} procwatch_t;

/* 0 on success; -1 with a message (e.g. not running as root). */
int procwatch_init(procwatch_t *p);

/* Start receiving events for the filesystem mount that contains path.
 * Marking the same mount again is harmless. */
int procwatch_mark(procwatch_t *p, const char *path);

typedef void (*proc_event_cb)(const proc_event_t *ev, void *ctx);

/* Read all pending events. Returns 0, or -1 on a fatal error. */
int procwatch_read(procwatch_t *p, proc_event_cb cb, void *ctx);

void procwatch_close(procwatch_t *p);

#endif /* PROCWATCH_H */
