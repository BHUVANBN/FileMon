#define _GNU_SOURCE

#include "procwatch.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/fanotify.h>
#include <unistd.h>

#define FAN_BUF_LEN 65536

int procwatch_init(procwatch_t *p) {
    p->fd = fanotify_init(FAN_CLASS_NOTIF | FAN_CLOEXEC | FAN_NONBLOCK,
                          O_RDONLY | O_LARGEFILE | O_CLOEXEC);
    if (p->fd < 0) {
        if (errno == EPERM) {
            fprintf(stderr, "Error: --track-processes needs root (it uses fanotify). "
                            "Run FileMon with sudo, or turn the option off.\n");
        } else {
            fprintf(stderr, "Error: fanotify is not available: %s\n", strerror(errno));
        }
        return -1;
    }
    return 0;
}

int procwatch_mark(procwatch_t *p, const char *path) {
    if (fanotify_mark(p->fd, FAN_MARK_ADD | FAN_MARK_MOUNT, FAN_CLOSE_WRITE, AT_FDCWD, path) != 0) {
        return -1;
    }
    return 0;
}

static void read_comm(pid_t pid, char *out, size_t len) {
    char p[64];
    snprintf(p, sizeof(p), "/proc/%d/comm", (int)pid);
    FILE *f = fopen(p, "re");
    if (f == NULL || fgets(out, (int)len, f) == NULL) {
        out[0] = '\0'; /* the process has already exited */
    } else {
        out[strcspn(out, "\n")] = '\0';
    }
    if (f) fclose(f);
}

static long read_uid(pid_t pid) {
    char p[64];
    snprintf(p, sizeof(p), "/proc/%d/status", (int)pid);
    FILE *f = fopen(p, "re");
    if (f == NULL) return -1;
    char line[256];
    long uid = -1;
    while (fgets(line, sizeof(line), f) != NULL) {
        if (strncmp(line, "Uid:", 4) == 0) {
            uid = strtol(line + 4, NULL, 10); /* real uid */
            break;
        }
    }
    fclose(f);
    return uid;
}

int procwatch_read(procwatch_t *p, proc_event_cb cb, void *ctx) {
    union {
        struct fanotify_event_metadata meta; /* alignment */
        char buf[FAN_BUF_LEN];
    } u;
    pid_t self = getpid();

    for (;;) {
        ssize_t len = read(p->fd, u.buf, sizeof(u.buf));
        if (len < 0) {
            if (errno == EAGAIN || errno == EINTR) return 0;
            return -1;
        }
        if (len == 0) return 0;

        struct fanotify_event_metadata *m = &u.meta;
        for (; FAN_EVENT_OK(m, len); m = FAN_EVENT_NEXT(m, len)) {
            if (m->vers != FANOTIFY_METADATA_VERSION) {
                fprintf(stderr, "fanotify: unexpected metadata version\n");
                return -1;
            }
            proc_event_t ev;
            memset(&ev, 0, sizeof(ev));

            if (m->mask & FAN_Q_OVERFLOW) {
                ev.overflow = true;
                cb(&ev, ctx);
                continue;
            }
            if (m->fd < 0) continue;

            char link[64];
            snprintf(link, sizeof(link), "/proc/self/fd/%d", m->fd);
            ssize_t n = readlink(link, ev.path, sizeof(ev.path) - 1);
            close(m->fd);
            if (n <= 0 || m->pid == self) continue;
            ev.path[n] = '\0';
            if (n > 10 && strcmp(ev.path + n - 10, " (deleted)") == 0) continue;

            ev.pid = m->pid;
            read_comm(ev.pid, ev.comm, sizeof(ev.comm));
            ev.uid = read_uid(ev.pid);
            cb(&ev, ctx);
        }
    }
}

void procwatch_close(procwatch_t *p) {
    if (p->fd >= 0) {
        close(p->fd);
        p->fd = -1;
    }
}
