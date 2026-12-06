#ifndef BACKUP_H
#define BACKUP_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>
#include <time.h>
#include "sha256.h"
#include "utils.h"

#define MAX_BACKUP_NAME 256

/*
 * Backup store layout (inside the backup folder):
 *
 *   objects/ab/cdef...[.gz]   file contents, named by their SHA-256 and
 *                             optionally gzip-compressed. Identical content
 *                             is stored only once, whichever file it came from.
 *   versions/<path-id>/<name> one small text file per saved version: original
 *                             path, time, size, permissions, SHA-256, entropy.
 *   tmp/                      work area (always on the same filesystem, so a
 *                             finished file can be rename()d into place atomically)
 *   ALERT                     present while a suspicious-activity alert is active
 *
 * A version's <name> looks like  report.txt~f90ca9d20dcd91c0~20261127T053212.741095Z
 * (file name ~ id of the original path ~ UTC time). It is what users pass to
 * "filemon recover".
 */

typedef struct {
    char name[MAX_BACKUP_NAME];
    char original_path[MAX_PATH_LEN];
    char sha256[SHA256_HEX_LEN];
    char object[96];              /* object file name inside objects/xx/ */
    time_t backup_time;
    off_t size;
    mode_t mode;
    double entropy;               /* bits per byte (0..8), -1 if unknown */
} backup_info_t;

typedef struct {
    unsigned keep;                /* versions per file, 0 = unlimited */
    unsigned keep_days;           /* 0 = no age limit */
    bool compress;
    unsigned long long max_file_size; /* 0 = unlimited */
    unsigned alert_hold_hours;    /* retention paused this long after an alert */
} store_options_t;

typedef enum {
    BACKUP_SUCCESS = 0,
    BACKUP_UNCHANGED = 1,         /* same content as the newest version */
    BACKUP_SKIPPED = 2,           /* not a regular file */
    BACKUP_TOO_LARGE = 3,         /* bigger than max_file_size */
    BACKUP_ERROR = -1,
    BACKUP_FILE_NOT_FOUND = -2,
    BACKUP_PERMISSION_DENIED = -3,
    BACKUP_DISK_FULL = -4,
    BACKUP_INVALID_NAME = -5,
    BACKUP_DESTINATION_EXISTS = -6,
    BACKUP_CORRUPT = -7,          /* stored content does not match its checksum */
    BACKUP_CONTENT_MISSING = -8   /* the version's stored content is gone */
} backup_status_t;

typedef struct {
    backup_status_t status;
    char name[MAX_BACKUP_NAME];
    char sha256[SHA256_HEX_LEN];
    off_t size;
    double entropy;               /* of the new content */
    double prev_entropy;          /* of the previous version, -1 if none */
    unsigned long long stored_bytes; /* bytes added to the store (0 if deduplicated) */
    unsigned pruned;              /* old versions removed by retention */
} backup_result_t;

/* Open the store. With create=true the folder structure is created. */
int backup_open(const char *backup_dir, const store_options_t *opts, bool create);

/* Back up one file. */
backup_status_t backup_create(const char *file_path, backup_result_t *result);

backup_status_t backup_read_info(const char *name, backup_info_t *info);

/* Restore a version. dest == NULL -> original location; a folder -> inside it.
 * The content is checked against its SHA-256 before anything is replaced. */
backup_status_t backup_restore(const char *name, const char *dest, bool force,
                               char *dest_out, size_t dest_out_len);

/* A file was renamed to a path whose new backup has content new_sha256.
 * If every version of old_path is younger than window_seconds and the newest
 * has that same content, old_path was a temporary file (e.g. an editor's
 * "write a temp file, then rename it over the original" save): its versions
 * are removed, as the content is kept under the new path. Nothing is removed
 * while an alert is active. Returns the number of versions removed. */
unsigned backup_forget_temp(const char *old_path, const char *new_sha256, long window_seconds);

/* Print versions grouped by file (all, or only filter_path). Returns count or -1. */
int backup_list(const char *filter_path);

/* Re-check every stored object against its checksum and every version against
 * its object. Prints problems. Returns the number of problems, -1 on error. */
int backup_verify(void);

/* Apply keep / keep_days to every file (not just ones that changed). */
unsigned backup_prune_all(void);

/* Delete stored objects no version refers to any more, and stale temp files,
 * if older than grace_seconds. Returns objects removed; freed bytes in *freed. */
int backup_gc(long grace_seconds, unsigned long long *freed);

/* Print a summary of the store. */
int backup_stats(void);

/* Suspicious-activity alert flag. While set (and younger than alert_hold_hours)
 * old versions are not deleted, so good copies survive an attack. */
int backup_alert_set(const char *reason);
bool backup_alert_get(char *reason, size_t reason_len, time_t *when);
int backup_alert_clear(void);
bool backup_retention_paused(void);

const char *backup_status_str(backup_status_t status);

#endif /* BACKUP_H */
