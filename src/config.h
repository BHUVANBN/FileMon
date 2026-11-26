#ifndef CONFIG_H
#define CONFIG_H

#include <stdbool.h>
#include <stddef.h>
#include "utils.h"

#define MAX_WATCH_DIRS 64
#define MAX_EXCLUDES 128
#define MAX_COMMAND_LEN 1024

/*
 * All settings, in one place. Values are filled in this order, each step
 * overriding the previous one:
 *   built-in defaults  ->  config file  ->  environment  ->  command line
 */
typedef struct {
    /* Storage */
    char backup_dir[MAX_PATH_LEN];
    char log_dir[MAX_PATH_LEN];
    char log_file[MAX_PATH_LEN];
    char pid_file[MAX_PATH_LEN];
    char config_file[MAX_PATH_LEN];   /* the file that was loaded, "" if none */

    /* What to watch */
    char *watch_dirs[MAX_WATCH_DIRS];
    size_t nwatch_dirs;
    char *excludes[MAX_EXCLUDES];
    size_t nexcludes;
    bool initial_backup;
    bool track_processes;             /* fanotify: record which program changed a file */

    /* Backups */
    unsigned keep;                    /* versions per file, 0 = unlimited */
    unsigned keep_days;               /* delete versions older than this, 0 = never */
    bool compress;                    /* gzip stored content */
    unsigned long long max_file_size; /* bytes, 0 = unlimited */

    /* Log */
    bool log_json;
    unsigned long long log_max_size;  /* rotate when larger, 0 = never */
    unsigned log_keep;                /* rotated files to keep */

    /* Alerts */
    bool alerts;
    unsigned alert_window;            /* seconds */
    unsigned alert_mass_changes;      /* changes within the window, 0 = off */
    unsigned alert_encrypted_files;   /* "became encrypted-looking" within the window, 0 = off */
    unsigned alert_hold_hours;        /* pause version clean-up this long after an alert */
    char alert_command[MAX_COMMAND_LEN];
} config_t;

void config_defaults(config_t *cfg);

/* Load a config file. If path is NULL the default location is used and a
 * missing file is not an error. Returns 0 on success, -1 on error (with a
 * message naming the file and line). */
int config_load(config_t *cfg, const char *path);

/* Apply FILEMON_BACKUP_DIR / FILEMON_LOG_DIR. */
void config_apply_env(config_t *cfg);

/* Derive log_file and pid_file. Call after everything else is set. */
int config_finalize(config_t *cfg);

/* Print the effective configuration in config-file syntax. */
void config_print(const config_t *cfg);

void config_free(config_t *cfg);

/* Helpers shared with the command line parser. */
int config_add_watch(config_t *cfg, const char *dir);
int config_add_exclude(config_t *cfg, const char *pattern);
int parse_size(const char *s, unsigned long long *out);   /* "10M", "1G", "512K", "1024" */
int parse_bool(const char *s, bool *out);                 /* yes/no, true/false, on/off, 1/0 */
int parse_uint(const char *s, unsigned *out);
int expand_path(const char *in, char *out, size_t out_len); /* "~/x" -> "/home/u/x", relative -> absolute */

#endif /* CONFIG_H */
