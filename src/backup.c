#include "backup.h"
#include <fcntl.h>
#include <dirent.h>
#include <sys/stat.h>

static char backup_dir[MAX_PATH_LEN] = "./backup";

static int copy_file_low_level(const char *src, const char *dst) {
    int src_fd, dst_fd;
    char buffer[4096];
    ssize_t bytes_read, bytes_written;
    
    src_fd = open(src, O_RDONLY);
    if (src_fd == -1) {
        return -1;
    }
    
    dst_fd = open(dst, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (dst_fd == -1) {
        close(src_fd);
        return -1;
    }
    
    while ((bytes_read = read(src_fd, buffer, sizeof(buffer))) > 0) {
        bytes_written = write(dst_fd, buffer, bytes_read);
        if (bytes_written != bytes_read) {
            close(src_fd);
            close(dst_fd);
            return -1;
        }
    }
    
    close(src_fd);
    close(dst_fd);
    
    return 0;
}

int backup_init(const char *backup_directory) {
    if (backup_directory != NULL) {
        strncpy(backup_dir, backup_directory, MAX_PATH_LEN - 1);
        backup_dir[MAX_PATH_LEN - 1] = '\0';
    }
    
    return create_directory(backup_dir);
}

backup_status_t backup_create_file(const char *file_path, pid_t pid, uid_t uid) {
    if (file_path == NULL || !file_exists(file_path)) {
        return BACKUP_FILE_NOT_FOUND;
    }
    
    char filename[MAX_FILENAME_LEN];
    const char *base_name = strrchr(file_path, '/');
    if (base_name == NULL) {
        base_name = file_path;
    } else {
        base_name++;
    }
    
    snprintf(filename, MAX_FILENAME_LEN, "%s_%d_%u_%ld", 
             base_name, pid, uid, time(NULL));
    
    char backup_path[MAX_PATH_LEN];
    int len = snprintf(backup_path, MAX_PATH_LEN, "%s/%s", backup_dir, filename);
    if (len >= MAX_PATH_LEN) {
        return BACKUP_ERROR;
    }
    
    if (copy_file_low_level(file_path, backup_path) == -1) {
        if (errno == ENOSPC) {
            return BACKUP_DISK_FULL;
        } else if (errno == EACCES || errno == EPERM) {
            return BACKUP_PERMISSION_DENIED;
        }
        return BACKUP_ERROR;
    }
    
    return BACKUP_SUCCESS;
}

backup_status_t backup_recover_file(const char *filename, const char *recover_path) {
    if (filename == NULL || recover_path == NULL) {
        return BACKUP_ERROR;
    }
    
    char backup_path[MAX_PATH_LEN];
    int len = snprintf(backup_path, MAX_PATH_LEN, "%s/%s", backup_dir, filename);
    if (len >= MAX_PATH_LEN) {
        return BACKUP_ERROR;
    }
    
    if (!file_exists(backup_path)) {
        return BACKUP_FILE_NOT_FOUND;
    }
    
    if (copy_file_low_level(backup_path, recover_path) == -1) {
        if (errno == ENOSPC) {
            return BACKUP_DISK_FULL;
        } else if (errno == EACCES || errno == EPERM) {
            return BACKUP_PERMISSION_DENIED;
        }
        return BACKUP_ERROR;
    }
    
    return BACKUP_SUCCESS;
}

backup_status_t backup_delete_file(const char *filename) {
    if (filename == NULL) {
        return BACKUP_ERROR;
    }
    
    char backup_path[MAX_PATH_LEN];
    int len = snprintf(backup_path, MAX_PATH_LEN, "%s/%s", backup_dir, filename);
    if (len >= MAX_PATH_LEN) {
        return BACKUP_ERROR;
    }
    
    if (unlink(backup_path) == -1) {
        if (errno == ENOENT) {
            return BACKUP_FILE_NOT_FOUND;
        } else if (errno == EACCES || errno == EPERM) {
            return BACKUP_PERMISSION_DENIED;
        }
        return BACKUP_ERROR;
    }
    
    return BACKUP_SUCCESS;
}

bool backup_exists(const char *filename) {
    if (filename == NULL) {
        return false;
    }
    
    char backup_path[MAX_PATH_LEN];
    int len = snprintf(backup_path, MAX_PATH_LEN, "%s/%s", backup_dir, filename);
    if (len >= MAX_PATH_LEN) {
        return false;
    }
    
    return file_exists(backup_path);
}

int backup_list_files(void) {
    DIR *dir;
    struct dirent *entry;
    int count = 0;
    
    dir = opendir(backup_dir);
    if (dir == NULL) {
        perror("opendir");
        return -1;
    }
    
    printf("Available backup files:\n");
    printf("======================\n");
    
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        
        char full_path[MAX_PATH_LEN];
        int len = snprintf(full_path, MAX_PATH_LEN, "%s/%s", backup_dir, entry->d_name);
        if (len >= MAX_PATH_LEN) {
            continue;
        }
        
        struct stat statbuf;
        if (stat(full_path, &statbuf) == 0 && S_ISREG(statbuf.st_mode)) {
            printf("%-40s %10ld bytes  %s",
                   entry->d_name, statbuf.st_size, 
                   ctime(&statbuf.st_mtime));
            count++;
        }
    }
    
    closedir(dir);
    
    if (count == 0) {
        printf("No backup files found.\n");
    }
    
    return count;
}

void backup_cleanup(void) {
    
}
