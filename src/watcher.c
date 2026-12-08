#define _GNU_SOURCE

#include "watcher.h"
#include "backup.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

/*
 * inotify events used for every folder:
 *  IN_CREATE        something appeared (new folders are watched at once)
 *  IN_CLOSE_WRITE   a file opened for writing was closed: one backup per save
 *                   (not used when fanotify process tracking is on; fanotify
 *                   delivers the same event plus the writer's PID)
 *  IN_DELETE        something was removed
 *  IN_MOVED_FROM/TO renames and moves
 *  IN_ONLYDIR | IN_DONT_FOLLOW   never follow symlinks (prevents loops)
 */
#define BASE_MASK (IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO | IN_ONLYDIR | IN_DONT_FOLLOW)

#define EVENT_BUF_LEN 65536
#define MAX_PENDING_MOVES 64
#define RESTORE_TMP_PATTERN ".filemon-restore-*"
#define GC_GRACE_SECONDS 600

#define TEMP_FILE_WINDOW 30   /* seconds; see backup_forget_temp() */
#define MOVE_PAIR_WAIT_MS 10  /* how long a lone MOVED_FROM waits for its MOVED_TO */

typedef struct {
    uint32_t cookie;
    bool is_dir;
    bool held;                /* already kept over from an earlier read() */
    char path[MAX_PATH_LEN];
} pending_move_t;

/* ======================================================================== */
/* Watch table                                                              */
/* ======================================================================== */

static watch_entry_t *find_by_wd(watcher_t *w, int wd) {
    for (size_t i = 0; i < w->nwatches; i++) {
        if (w->watches[i].wd == wd) return &w->watches[i];
    }
    return NULL;
}

static bool is_watched_dir(const watcher_t *w, const char *dir) {
    for (size_t i = 0; i < w->nwatches; i++) {
        if (strcmp(w->watches[i].path, dir) == 0) return true;
    }
    return false;
}

static void remove_entry_at(watcher_t *w, size_t i) {
    free(w->watches[i].path);
    w->watches[i] = w->watches[w->nwatches - 1];
    w->nwatches--;
}

static void remove_by_wd(watcher_t *w, int wd) {
    for (size_t i = 0; i < w->nwatches; i++) {
        if (w->watches[i].wd == wd) {
            remove_entry_at(w, i);
            return;
        }
    }
}

static void unwatch_subtree(watcher_t *w, const char *dir) {
    size_t i = 0;
    while (i < w->nwatches) {
        if (path_is_within(w->watches[i].path, dir)) {
            inotify_rm_watch(w->inotify_fd, w->watches[i].wd);
            remove_entry_at(w, i);
        } else {
            i++;
        }
    }
}

static void rename_subtree(watcher_t *w, const char *from, const char *to) {
    size_t flen = strlen(from);
    for (size_t i = 0; i < w->nwatches; i++) {
        if (!path_is_within(w->watches[i].path, from)) continue;
        char updated[MAX_PATH_LEN];
        int n = snprintf(updated, sizeof(updated), "%s%s", to, w->watches[i].path + flen);
        if (n < 0 || (size_t)n >= sizeof(updated)) continue;
        free(w->watches[i].path);
        w->watches[i].path = safe_strdup(updated);
    }
}

/* ======================================================================== */
/* Exclusions                                                               */
/* ======================================================================== */

static bool is_excluded_name(const watcher_t *w, const char *name) {
    if (fnmatch(RESTORE_TMP_PATTERN, name, 0) == 0) return true;
    for (size_t i = 0; i < w->nexclude_patterns; i++) {
        if (fnmatch(w->exclude_patterns[i], name, 0) == 0) return true;
    }
    return false;
}

static bool is_excluded_dir(const watcher_t *w, const char *path) {
    for (size_t i = 0; i < w->nexcluded_dirs; i++) {
        if (path_is_within(path, w->excluded_dirs[i])) return true;
    }
    return false;
}

/* ======================================================================== */
/* Alerts                                                                   */
/* ======================================================================== */

extern char **environ;

static void run_alert_command(const char *command, const char *reason, const char *path) {
    /* Build the environment *before* fork(): after fork() in a threaded
     * program only async-signal-safe calls are allowed (no malloc/setenv). */
    size_t n = 0;
    while (environ[n] != NULL) n++;
    char **envp = safe_malloc((n + 3) * sizeof(*envp));
    size_t k = 0;
    for (size_t i = 0; i < n; i++) {
        if (strncmp(environ[i], "FILEMON_ALERT=", 14) && strncmp(environ[i], "FILEMON_ALERT_PATH=", 19)) {
            envp[k++] = environ[i];
        }
    }
    size_t la = strlen(reason) + 15, lp = strlen(path) + 20;
    char *ea = safe_malloc(la), *ep = safe_malloc(lp);
    snprintf(ea, la, "FILEMON_ALERT=%s", reason);
    snprintf(ep, lp, "FILEMON_ALERT_PATH=%s", path);
    envp[k++] = ea;
    envp[k++] = ep;
    envp[k] = NULL;
    char *const argv[] = { "sh", "-c", (char *)command, NULL };

    /* Double fork: the grandchild runs the command and is adopted by init,
     * so we never wait for it and never leave zombies behind. */
    pid_t pid = fork();
    if (pid == 0) {
        if (fork() == 0) {
            setsid();
            execve("/bin/sh", argv, envp);
            _exit(127);
        }
        _exit(0);
    }
    if (pid > 0) {
        while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {
        }
    }
    free(ea);
    free(ep);
    free(envp);
}

static void raise_alert(watcher_t *w, const char *reason, const char *path) {
    log_record_t r = { "ALERT", path, reason, NULL, 0, -1, NULL };
    logger_write(w->logger, &r);
    if (backup_alert_set(reason) == 0) {
        logger_log(w->logger, "ALERT", path,
                   "old versions will be kept (not cleaned up) until the alert is cleared or expires; "
                   "run 'filemon clear-alert' once you have checked your files");
    }
    if (w->opts.alert_command != NULL && w->opts.alert_command[0] != '\0') {
        run_alert_command(w->opts.alert_command, reason, path);
    }
}

static void note_change(watcher_t *w, const char *path) {
    char reason[256];
    if (detector_record_change(&w->detector, time(NULL), reason, sizeof(reason))) {
        raise_alert(w, reason, path);
    }
}

/* ======================================================================== */
/* Backups                                                                  */
/* ======================================================================== */

/* who may be NULL (unknown writer); out may be NULL. */
static backup_status_t do_backup(watcher_t *w, const char *path, const proc_event_t *who,
                                 backup_result_t *out) {
    backup_result_t local;
    backup_result_t *resp = out ? out : &local;
    backup_status_t s = backup_create(path, resp);
    backup_result_t res = *resp;
    char detail[160];
    log_record_t r = { "BACKUP", path, NULL, NULL, 0, -1, NULL };
    if (who != NULL) {
        r.pid = who->pid;
        r.uid = who->uid;
        r.process = who->comm;
    }

    switch (s) {
        case BACKUP_SUCCESS:
            r.backup = res.name;
            logger_write(w->logger, &r);
            break;
        case BACKUP_TOO_LARGE:
            r.event = "SKIPPED";
            r.detail = "larger than max_file_size, not backed up";
            logger_write(w->logger, &r);
            break;
        case BACKUP_UNCHANGED:
        case BACKUP_SKIPPED:
        case BACKUP_FILE_NOT_FOUND:   /* short-lived temp file, already gone */
            break;
        default:
            snprintf(detail, sizeof(detail), "backup failed: %s", backup_status_str(s));
            r.event = "ERROR";
            r.detail = detail;
            logger_write(w->logger, &r);
            break;
    }

    if ((s == BACKUP_SUCCESS || s == BACKUP_UNCHANGED) &&
        detector_looks_encrypted(res.prev_entropy, res.entropy, (long long)res.size)) {
        snprintf(detail, sizeof(detail),
                 "content now looks encrypted (randomness %.1f -> %.1f bits/byte)",
                 res.prev_entropy, res.entropy);
        r.event = "SUSPICIOUS";
        r.backup = NULL;
        r.detail = detail;
        logger_write(w->logger, &r);
        char reason[256];
        if (detector_record_encrypted(&w->detector, time(NULL), reason, sizeof(reason))) {
            raise_alert(w, reason, path);
        }
    }
    return s;
}

/* ======================================================================== */
/* Adding watches                                                           */
/* ======================================================================== */

static int add_watch_recursive(watcher_t *w, const char *dir, bool scan_files, bool is_root) {
    if (is_excluded_dir(w, dir)) return 0;

    uint32_t mask = BASE_MASK | (w->tracking ? 0 : IN_CLOSE_WRITE);
    int wd = inotify_add_watch(w->inotify_fd, dir, mask);
    if (wd < 0) {
        int err = errno;
        if (err == ENOSPC) {
            fprintf(stderr, "Cannot watch %s: inotify watch limit reached. Raise it with:\n"
                            "  sudo sysctl fs.inotify.max_user_watches=524288\n", dir);
        } else if (is_root || err != ENOENT) {
            fprintf(stderr, "Cannot watch %s: %s\n", dir, strerror(err));
        }
        char detail[96];
        snprintf(detail, sizeof(detail), "cannot watch folder: %s", strerror(err));
        logger_log(w->logger, "ERROR", dir, detail);
        return -1;
    }

    watch_entry_t *existing = find_by_wd(w, wd);
    if (existing != NULL) {
        /* Reached the same folder twice: refresh the path, don't descend. */
        if (strcmp(existing->path, dir) != 0) {
            free(existing->path);
            existing->path = safe_strdup(dir);
        }
        return 0;
    }

    if (w->nwatches == w->watches_cap) {
        w->watches_cap = w->watches_cap ? w->watches_cap * 2 : 64;
        w->watches = safe_realloc(w->watches, w->watches_cap * sizeof(*w->watches));
    }
    w->watches[w->nwatches].wd = wd;
    w->watches[w->nwatches].path = safe_strdup(dir);
    w->nwatches++;

    if (w->tracking && procwatch_mark(&w->proc, dir) != 0) {
        logger_log(w->logger, "ERROR", dir, "fanotify cannot track this folder's filesystem");
    }

    DIR *d = opendir(dir);
    if (d == NULL) return is_root ? -1 : 0;

    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..") || is_excluded_name(w, e->d_name)) continue;
        char full[MAX_PATH_LEN];
        if (path_join(full, sizeof(full), dir, e->d_name) != 0) {
            logger_log(w->logger, "ERROR", dir, "path too long, entry skipped");
            continue;
        }
        struct stat st;
        if (lstat(full, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            if (scan_files && !is_root) logger_log(w->logger, "CREATE", full, "folder");
            add_watch_recursive(w, full, scan_files, false);
        } else if (scan_files && S_ISREG(st.st_mode)) {
            do_backup(w, full, NULL, NULL);
        }
    }
    closedir(d);
    return 0;
}

/* ======================================================================== */
/* Public API                                                               */
/* ======================================================================== */

watcher_status_t watcher_init(watcher_t *w, logger_t *logger, const watcher_options_t *opts) {
    if (w == NULL || logger == NULL || opts == NULL) return WATCHER_ERROR;
    memset(w, 0, sizeof(*w));
    w->inotify_fd = -1;
    w->proc.fd = -1;
    w->logger = logger;
    w->opts = *opts;
    if (w->opts.maintenance_interval == 0) w->opts.maintenance_interval = 3600;

    w->inotify_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (w->inotify_fd < 0) {
        perror("inotify_init1");
        return WATCHER_INIT_FAILED;
    }
    if (opts->track_processes) {
        if (procwatch_init(&w->proc) != 0) return WATCHER_INIT_FAILED;
        w->tracking = true;
    }
    detector_init(&w->detector, opts->alerts, opts->alert_window,
                  opts->alert_mass_changes, opts->alert_encrypted_files);
    return WATCHER_SUCCESS;
}

int watcher_add_root(watcher_t *w, const char *root) {
    if (root[0] != '/' || !is_directory(root)) {
        fprintf(stderr, "%s does not exist or is not a directory\n", root);
        return -1;
    }
    w->roots = safe_realloc(w->roots, (w->nroots + 1) * sizeof(*w->roots));
    w->roots[w->nroots++] = safe_strdup(root);
    return 0;
}

void watcher_exclude_dir(watcher_t *w, const char *dir) {
    w->excluded_dirs = safe_realloc(w->excluded_dirs, (w->nexcluded_dirs + 1) * sizeof(*w->excluded_dirs));
    w->excluded_dirs[w->nexcluded_dirs++] = safe_strdup(dir);
}

void watcher_exclude_pattern(watcher_t *w, const char *pattern) {
    w->exclude_patterns = safe_realloc(w->exclude_patterns,
                                       (w->nexclude_patterns + 1) * sizeof(*w->exclude_patterns));
    w->exclude_patterns[w->nexclude_patterns++] = safe_strdup(pattern);
}

int watcher_start(watcher_t *w) {
    if (w->nroots == 0) return -1;
    for (size_t i = 0; i < w->nroots; i++) {
        if (add_watch_recursive(w, w->roots[i], w->opts.initial_backup, true) != 0) return -1;
    }
    return (int)w->nwatches;
}

static void handle_event(watcher_t *w, const struct inotify_event *ev,
                         pending_move_t *pending, size_t *npending) {
    if (ev->mask & IN_Q_OVERFLOW) {
        logger_log(w->logger, "OVERFLOW", w->roots[0], "kernel event queue overflowed, some events were lost");
        return;
    }
    if (ev->mask & IN_IGNORED) {
        remove_by_wd(w, ev->wd);
        return;
    }
    if (ev->len == 0) return;

    watch_entry_t *entry = find_by_wd(w, ev->wd);
    if (entry == NULL || is_excluded_name(w, ev->name)) return;

    char full[MAX_PATH_LEN];
    if (path_join(full, sizeof(full), entry->path, ev->name) != 0) {
        logger_log(w->logger, "ERROR", entry->path, "path too long, event skipped");
        return;
    }
    bool is_dir = (ev->mask & IN_ISDIR) != 0;
    if (is_dir && is_excluded_dir(w, full)) return;
    const char *kind = is_dir ? "folder" : NULL;

    if (ev->mask & IN_CREATE) {
        logger_log(w->logger, "CREATE", full, kind);
        if (is_dir) add_watch_recursive(w, full, true, false);
    } else if (ev->mask & IN_CLOSE_WRITE) {
        logger_log(w->logger, "MODIFY", full, NULL);
        note_change(w, full);
        do_backup(w, full, NULL, NULL);
    } else if (ev->mask & IN_DELETE) {
        logger_log(w->logger, "DELETE", full, kind);
        note_change(w, full);
    } else if (ev->mask & IN_MOVED_FROM) {
        logger_log(w->logger, "MOVED_FROM", full, kind);
        note_change(w, full);
        /* Remember the move until its MOVED_TO: a folder's watches must
         * follow it, and a file may turn out to be an editor's temp file. */
        if (*npending == MAX_PENDING_MOVES) {
            if (pending[0].is_dir) unwatch_subtree(w, pending[0].path);
            memmove(pending, pending + 1, (MAX_PENDING_MOVES - 1) * sizeof(*pending));
            (*npending)--;
        }
        pending[*npending].cookie = ev->cookie;
        pending[*npending].is_dir = is_dir;
        pending[*npending].held = false;
        memcpy(pending[*npending].path, full, sizeof(full));
        (*npending)++;
    } else if (ev->mask & IN_MOVED_TO) {
        logger_log(w->logger, "MOVED_TO", full, kind);
        if (!is_dir) {
            backup_result_t res;
            backup_status_t s = do_backup(w, full, NULL, &res);
            for (size_t i = 0; i < *npending; i++) {
                if (pending[i].cookie != ev->cookie || pending[i].is_dir) continue;
                if (s == BACKUP_SUCCESS || s == BACKUP_UNCHANGED) {
                    backup_forget_temp(pending[i].path, res.sha256, TEMP_FILE_WINDOW);
                }
                pending[i] = pending[--(*npending)];
                break;
            }
            return;
        }
        for (size_t i = 0; i < *npending; i++) {
            if (pending[i].cookie == ev->cookie && pending[i].is_dir) {
                rename_subtree(w, pending[i].path, full);
                pending[i] = pending[--(*npending)];
                return;
            }
        }
        add_watch_recursive(w, full, true, false);
    }
}

/* fanotify: a file was written and closed, and we know by whom. */
static void handle_proc_event(const proc_event_t *ev, void *ctx) {
    watcher_t *w = ctx;
    if (ev->overflow) {
        logger_log(w->logger, "OVERFLOW", w->roots[0], "fanotify queue overflowed, some events were lost");
        return;
    }
    /* fanotify reports the whole filesystem: keep only files directly inside
     * a folder we watch (this also applies exclusions). */
    char dir[MAX_PATH_LEN];
    copy_string(dir, sizeof(dir), ev->path);
    char *slash = strrchr(dir, '/');
    if (slash == NULL || slash == dir) return;
    *slash = '\0';
    if (is_excluded_name(w, slash + 1) || !is_watched_dir(w, dir)) return;

    log_record_t r = { "MODIFY", ev->path, NULL, NULL, ev->pid, ev->uid, ev->comm };
    logger_write(w->logger, &r);
    note_change(w, ev->path);
    do_backup(w, ev->path, ev, NULL);
}

static void maintenance(watcher_t *w) {
    unsigned pruned = backup_prune_all();
    unsigned long long freed = 0;
    int removed = backup_gc(GC_GRACE_SECONDS, &freed);
    if (pruned > 0 || removed > 0) {
        char detail[160];
        snprintf(detail, sizeof(detail), "removed %u old version(s) and %d unused stored object(s), freed %llu bytes",
                 pruned, removed > 0 ? removed : 0, freed);
        logger_log(w->logger, "CLEANUP", w->roots[0], detail);
    }
}

int watcher_run(watcher_t *w, volatile sig_atomic_t *stop) {
    union {
        struct inotify_event ev; /* alignment */
        char buf[EVENT_BUF_LEN];
    } u;
    pending_move_t *pending = safe_malloc(MAX_PENDING_MOVES * sizeof(*pending));
    size_t npending = 0;
    int rc = 0;

    struct pollfd pfd[2] = {
        { .fd = w->inotify_fd, .events = POLLIN, .revents = 0 },
        { .fd = w->tracking ? w->proc.fd : -1, .events = POLLIN, .revents = 0 },
    };

    while (!*stop) {
        time_t now = time(NULL);
        if (now - w->last_maintenance >= (time_t)w->opts.maintenance_interval) {
            w->last_maintenance = now;
            maintenance(w);
        }

        /* Wakes on events, on signals (EINTR) or after 1 s, so a stop request
         * is noticed promptly. */
        int r = poll(pfd, 2, 1000);
        if (r < 0) {
            if (errno == EINTR) continue;
            perror("poll");
            rc = -1;
            break;
        }
        if (r == 0) continue;

        if (pfd[1].revents & POLLIN) {
            if (procwatch_read(&w->proc, handle_proc_event, w) != 0) {
                logger_log(w->logger, "ERROR", w->roots[0], "fanotify read failed, process tracking stopped");
                pfd[1].fd = -1;
            }
        }

        if (!(pfd[0].revents & POLLIN)) continue;
        ssize_t len = read(w->inotify_fd, u.buf, sizeof(u.buf));
        if (len < 0) {
            if (errno == EINTR || errno == EAGAIN) continue;
            perror("read");
            rc = -1;
            break;
        }

        /* Always advance by the event's real size, whatever we do with it. */
        for (char *p = u.buf; p < u.buf + len;) {
            const struct inotify_event *ev = (const struct inotify_event *)p;
            p += sizeof(struct inotify_event) + ev->len;
            handle_event(w, ev, pending, &npending);
        }

        /* A rename's MOVED_FROM and MOVED_TO usually arrive in the same read(),
         * but the kernel does not guarantee it (inotify(7)). If a new MOVED_FROM
         * is still unmatched, wait briefly for more events and keep it for the
         * next read() (once). What is still unmatched after that left the tree. */
        bool hold = false;
        for (size_t i = 0; i < npending && !hold; i++) hold = !pending[i].held;
        if (hold) {
            struct pollfd more = { .fd = w->inotify_fd, .events = POLLIN };
            hold = poll(&more, 1, MOVE_PAIR_WAIT_MS) > 0;
        }
        size_t kept = 0;
        for (size_t i = 0; i < npending; i++) {
            if (hold && !pending[i].held) {
                pending[i].held = true;
                pending[kept++] = pending[i];
            } else if (pending[i].is_dir) {
                unwatch_subtree(w, pending[i].path);
            }
        }
        npending = kept;

        if (w->nwatches == 0) {
            logger_log(w->logger, "STOPPED", w->roots[0], "no watched folder exists any more");
            break;
        }
    }

    free(pending);
    return rc;
}

static void free_strings(char ***list, size_t *n) {
    for (size_t i = 0; i < *n; i++) free((*list)[i]);
    free(*list);
    *list = NULL;
    *n = 0;
}

void watcher_destroy(watcher_t *w) {
    if (w == NULL) return;
    if (w->inotify_fd >= 0) {
        close(w->inotify_fd);
        w->inotify_fd = -1;
    }
    procwatch_close(&w->proc);
    detector_destroy(&w->detector);
    for (size_t i = 0; i < w->nwatches; i++) free(w->watches[i].path);
    free(w->watches);
    w->watches = NULL;
    w->nwatches = w->watches_cap = 0;
    free_strings(&w->roots, &w->nroots);
    free_strings(&w->excluded_dirs, &w->nexcluded_dirs);
    free_strings(&w->exclude_patterns, &w->nexclude_patterns);
}
