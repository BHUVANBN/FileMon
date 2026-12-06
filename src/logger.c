#define _GNU_SOURCE

#include "logger.h"
#include "utils.h"

#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static void *logger_worker_thread(void *arg);

/* ------------------------------------------------------------------------ */
/* A tiny growable string                                                   */
/* ------------------------------------------------------------------------ */

typedef struct {
    char *s;
    size_t len, cap;
} sbuf_t;

static void sb_reserve(sbuf_t *b, size_t extra) {
    if (b->len + extra + 1 > b->cap) {
        b->cap = (b->len + extra + 1) * 2;
        b->s = safe_realloc(b->s, b->cap);
    }
}

static void sb_add(sbuf_t *b, const char *s) {
    size_t n = strlen(s);
    sb_reserve(b, n);
    memcpy(b->s + b->len, s, n + 1);
    b->len += n;
}

static void sb_printf(sbuf_t *b, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char probe[1];
    int n = vsnprintf(probe, sizeof(probe), fmt, ap); /* just measures the length */
    va_end(ap);
    if (n < 0) return;
    sb_reserve(b, (size_t)n);
    va_start(ap, fmt);
    vsnprintf(b->s + b->len, (size_t)n + 1, fmt, ap);
    va_end(ap);
    b->len += (size_t)n;
}

static void sb_json_string(sbuf_t *b, const char *s) {
    sb_add(b, "\"");
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        switch (*p) {
            case '"':  sb_add(b, "\\\""); break;
            case '\\': sb_add(b, "\\\\"); break;
            case '\n': sb_add(b, "\\n"); break;
            case '\r': sb_add(b, "\\r"); break;
            case '\t': sb_add(b, "\\t"); break;
            default:
                if (*p < 0x20) {
                    sb_printf(b, "\\u%04x", *p);
                } else {
                    char c[2] = { (char)*p, '\0' };
                    sb_add(b, c);
                }
        }
    }
    sb_add(b, "\"");
}

/* ------------------------------------------------------------------------ */
/* Formatting                                                               */
/* ------------------------------------------------------------------------ */

static char *format_record(const logger_t *logger, const log_record_t *r) {
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    sbuf_t b = { NULL, 0, 0 };

    if (logger->opts.json) {
        char ts[40], off[8];
        strftime(ts, sizeof(ts), "%Y-%m-%dT%H:%M:%S", &tm);
        strftime(off, sizeof(off), "%z", &tm); /* +0530 -> +05:30 */
        sb_printf(&b, "{\"time\":\"%s%.3s:%.2s\",\"event\":", ts, off, off + 3);
        sb_json_string(&b, r->event);
        sb_add(&b, ",\"path\":");
        sb_json_string(&b, r->path);
        if (r->backup) { sb_add(&b, ",\"backup\":"); sb_json_string(&b, r->backup); }
        if (r->detail) { sb_add(&b, ",\"detail\":"); sb_json_string(&b, r->detail); }
        if (r->pid > 0) sb_printf(&b, ",\"pid\":%d", (int)r->pid);
        if (r->uid >= 0) sb_printf(&b, ",\"uid\":%ld", r->uid);
        if (r->process && r->process[0]) { sb_add(&b, ",\"process\":"); sb_json_string(&b, r->process); }
        sb_add(&b, "}");
    } else {
        char ts[TIMESTAMP_LEN];
        strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tm);
        /* One record per line: control characters in names are escaped. */
        char *shown = safe_malloc(2 * MAX_PATH_LEN);
        sb_printf(&b, "[%s] %-10s %s", ts, r->event, display_name(r->path, shown, 2 * MAX_PATH_LEN));
        free(shown);
        bool open = false;
        if (r->backup) { sb_printf(&b, " (saved as %s", r->backup); open = true; }
        if (r->detail) { sb_printf(&b, "%s%s", open ? "; " : " (", r->detail); open = true; }
        if (r->pid > 0) {
            if (r->process && r->process[0]) {
                sb_printf(&b, "%sby %s (pid %d", open ? "; " : " (", r->process, (int)r->pid);
                if (r->uid >= 0) sb_printf(&b, ", uid %ld", r->uid);
                sb_add(&b, ")");
            } else {
                /* Short-lived writers (e.g. "echo > file") are often gone
                 * before /proc can be read; the PID is all we know. */
                sb_printf(&b, "%sby pid %d (process already exited)", open ? "; " : " (", (int)r->pid);
            }
            open = true;
        }
        if (open) sb_add(&b, ")");
    }
    return b.s;
}

/* ------------------------------------------------------------------------ */
/* Public API                                                               */
/* ------------------------------------------------------------------------ */

static int open_log(logger_t *logger) {
    logger->log_file = fopen(logger->path, "ae");
    if (logger->log_file == NULL) return -1;
    chmod(logger->path, 0600);
    struct stat st;
    logger->size = (fstat(fileno(logger->log_file), &st) == 0) ? (unsigned long long)st.st_size : 0;
    return 0;
}

int logger_init(logger_t *logger, const char *log_file_path, const logger_options_t *opts) {
    if (logger == NULL || log_file_path == NULL) return LOG_ERROR;

    memset(logger, 0, sizeof(*logger));
    if (opts != NULL) logger->opts = *opts;
    if (copy_string(logger->path, sizeof(logger->path), log_file_path) != 0) return LOG_ERROR;

    if (pthread_mutex_init(&logger->mutex, NULL) != 0) return LOG_ERROR;
    if (pthread_cond_init(&logger->cond, NULL) != 0) {
        pthread_mutex_destroy(&logger->mutex);
        return LOG_ERROR;
    }
    if (open_log(logger) != 0) {
        fprintf(stderr, "Cannot open log file %s: %s\n", log_file_path, strerror(errno));
        pthread_mutex_destroy(&logger->mutex);
        pthread_cond_destroy(&logger->cond);
        return LOG_ERROR;
    }
    if (pthread_create(&logger->worker_thread, NULL, logger_worker_thread, logger) != 0) {
        perror("pthread_create");
        fclose(logger->log_file);
        pthread_mutex_destroy(&logger->mutex);
        pthread_cond_destroy(&logger->cond);
        return LOG_ERROR;
    }
    return LOG_SUCCESS;
}

int logger_write(logger_t *logger, const log_record_t *rec) {
    if (logger == NULL || rec == NULL || rec->event == NULL || rec->path == NULL) return LOG_ERROR;

    char *line = format_record(logger, rec);
    if (line == NULL) return LOG_ERROR;

    pthread_mutex_lock(&logger->mutex);
    if (logger->shutdown) {
        pthread_mutex_unlock(&logger->mutex);
        free(line);
        return LOG_ERROR;
    }
    if (logger->queued >= LOGGER_MAX_QUEUE) {
        logger->dropped++;
        pthread_mutex_unlock(&logger->mutex);
        free(line);
        return LOG_QUEUE_FULL;
    }
    log_node_t *node = safe_malloc(sizeof(*node));
    node->line = line;
    node->next = NULL;
    if (logger->tail == NULL) logger->head = node;
    else logger->tail->next = node;
    logger->tail = node;
    logger->queued++;
    pthread_cond_signal(&logger->cond);
    pthread_mutex_unlock(&logger->mutex);
    return LOG_SUCCESS;
}

int logger_log(logger_t *logger, const char *event, const char *path, const char *detail) {
    log_record_t r = { event, path, detail, NULL, 0, -1, NULL };
    return logger_write(logger, &r);
}

/* filemon.log -> filemon.log.1 -> ... -> filemon.log.N (oldest dropped). */
static void rotate(logger_t *logger) {
    fclose(logger->log_file);
    logger->log_file = NULL;
    char from[4200], to[4200];
    for (unsigned i = logger->opts.keep; i >= 1; i--) {
        snprintf(to, sizeof(to), "%s.%u", logger->path, i);
        if (i == 1) snprintf(from, sizeof(from), "%s", logger->path);
        else snprintf(from, sizeof(from), "%s.%u", logger->path, i - 1);
        rename(from, to);
    }
    if (logger->opts.keep == 0) unlink(logger->path);
    if (open_log(logger) != 0) {
        /* Keep going without a file rather than crash; report on stderr. */
        fprintf(stderr, "Cannot reopen log file %s: %s\n", logger->path, strerror(errno));
    }
}

static void write_line(logger_t *logger, const char *line) {
    if (logger->log_file != NULL) {
        fprintf(logger->log_file, "%s\n", line);
        fflush(logger->log_file);
        logger->size += strlen(line) + 1;
        if (logger->opts.max_size > 0 && logger->size >= logger->opts.max_size) rotate(logger);
    }
    if (logger->opts.echo_stdout) {
        printf("%s\n", line);
        fflush(stdout);
    }
}

static void *logger_worker_thread(void *arg) {
    logger_t *logger = arg;
    for (;;) {
        pthread_mutex_lock(&logger->mutex);
        while (logger->head == NULL && !logger->shutdown) {
            pthread_cond_wait(&logger->cond, &logger->mutex);
        }
        if (logger->head == NULL && logger->shutdown) {
            pthread_mutex_unlock(&logger->mutex);
            break;
        }
        log_node_t *node = logger->head;
        logger->head = node->next;
        if (logger->head == NULL) logger->tail = NULL;
        logger->queued--;
        unsigned long dropped = logger->dropped;
        logger->dropped = 0;
        pthread_mutex_unlock(&logger->mutex);

        if (dropped > 0) {
            char note[160];
            if (logger->opts.json) {
                snprintf(note, sizeof(note), "{\"event\":\"DROPPED\",\"path\":\"\",\"detail\":\"%lu log lines dropped, queue full\"}", dropped);
            } else {
                snprintf(note, sizeof(note), "[logger] %lu log lines dropped because the queue was full", dropped);
            }
            write_line(logger, note);
        }
        write_line(logger, node->line);
        free(node->line);
        free(node);
    }
    return NULL;
}

void logger_destroy(logger_t *logger) {
    if (logger == NULL) return;
    pthread_mutex_lock(&logger->mutex);
    logger->shutdown = true;
    pthread_cond_broadcast(&logger->cond);
    pthread_mutex_unlock(&logger->mutex);
    pthread_join(logger->worker_thread, NULL);
    if (logger->log_file != NULL) {
        fclose(logger->log_file);
        logger->log_file = NULL;
    }
    pthread_mutex_destroy(&logger->mutex);
    pthread_cond_destroy(&logger->cond);
}
