#ifndef WATCHER_H
#define WATCHER_H

#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>
#include "detector.h"
#include "logger.h"
#include "procwatch.h"
#include "utils.h"

/* One inotify watch = one directory. inotify reports only (watch descriptor,
 * file name), so we remember which path each watch descriptor belongs to. */
typedef struct {
    int wd;
    char *path;
} watch_entry_t;

typedef struct {
    bool initial_backup;          /* back up every existing file at start */
    bool track_processes;         /* fanotify: record which program wrote a file */
    bool alerts;
    unsigned alert_window;
    unsigned alert_mass_changes;
    unsigned alert_encrypted_files;
    const char *alert_command;    /* run through /bin/sh on an alert, may be NULL/"" */
    unsigned maintenance_interval;/* seconds between retention + clean-up runs */
} watcher_options_t;

typedef struct {
    int inotify_fd;
    logger_t *logger;
    watcher_options_t opts;

    char **roots;
    size_t nroots;

    watch_entry_t *watches;
    size_t nwatches;
    size_t watches_cap;

    char **excluded_dirs;
    size_t nexcluded_dirs;
    char **exclude_patterns;
    size_t nexclude_patterns;

    procwatch_t proc;
    bool tracking;
    detector_t detector;
    time_t last_maintenance;
} watcher_t;

typedef enum {
    WATCHER_SUCCESS = 0,
    WATCHER_ERROR = -1,
    WATCHER_INIT_FAILED = -2
} watcher_status_t;

watcher_status_t watcher_init(watcher_t *w, logger_t *logger, const watcher_options_t *opts);

/* Add a folder to watch (absolute, symlink-free). */
int watcher_add_root(watcher_t *w, const char *root);

/* Never watch this folder or anything below it. */
void watcher_exclude_dir(watcher_t *w, const char *dir);

/* Ignore files and folders whose name matches this shell pattern. */
void watcher_exclude_pattern(watcher_t *w, const char *pattern);

/* Watch every root. Returns the number of folders watched, or -1. */
int watcher_start(watcher_t *w);

/* Handle events until *stop becomes non-zero. 0 on a clean stop. */
int watcher_run(watcher_t *w, volatile sig_atomic_t *stop);

void watcher_destroy(watcher_t *w);

#endif /* WATCHER_H */
