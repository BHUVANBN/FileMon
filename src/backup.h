#ifndef BACKUP_H
#define BACKUP_H

#include <stdbool.h>
#include <sys/types.h>
#include "utils.h"

typedef struct {
    char original_path[MAX_PATH_LEN];
    char backup_path[MAX_PATH_LEN];
    time_t backup_time;
    pid_t creator_pid;
    uid_t creator_uid;
} backup_info_t;

typedef enum {
    BACKUP_SUCCESS = 0,
    BACKUP_ERROR = -1,
    BACKUP_FILE_NOT_FOUND = -2,
    BACKUP_PERMISSION_DENIED = -3,
    BACKUP_DISK_FULL = -4
} backup_status_t;

int backup_init(const char *backup_dir);
backup_status_t backup_create_file(const char *file_path, pid_t pid, uid_t uid);
backup_status_t backup_recover_file(const char *filename, const char *recover_path);
backup_status_t backup_delete_file(const char *filename);
bool backup_exists(const char *filename);
int backup_list_files(void);
void backup_cleanup(void);

#endif /* BACKUP_H */
