#define _POSIX_C_SOURCE 200809L

#include "watcher.h"
#include <dirent.h>
#include <limits.h>
#include <stdlib.h>

const char *event_type_to_string(filemon_event_type_t type) {
    switch (type) {
        case EVENT_CREATE:    return "CREATE";
        case EVENT_MODIFY:    return "MODIFY";
        case EVENT_DELETE:    return "DELETE";
        case EVENT_MOVED_FROM: return "MOVED_FROM";
        case EVENT_MOVED_TO:   return "MOVED_TO";
        default:              return "UNKNOWN";
    }
}

filemon_event_type_t mask_to_event_type(uint32_t mask) {
    if (mask & IN_CREATE) {
        return EVENT_CREATE;
    } else if (mask & IN_MODIFY) {
        return EVENT_MODIFY;
    } else if (mask & IN_DELETE) {
        return EVENT_DELETE;
    } else if (mask & IN_MOVED_FROM) {
        return EVENT_MOVED_FROM;
    } else if (mask & IN_MOVED_TO) {
        return EVENT_MOVED_TO;
    }
    return EVENT_UNKNOWN;
}

static int add_single_watch(watcher_t *watcher, const char *path) {
    uint32_t mask = IN_CREATE | IN_MODIFY | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO;
    int wd = inotify_add_watch(watcher->inotify_fd, path, mask);
    
    if (wd == -1) {
        fprintf(stderr, "Failed to add watch for %s: %s\n", path, strerror(errno));
        return -1;
    }
    
    return wd;
}

int add_watch_recursive(watcher_t *watcher, const char *path) {
    if (!is_directory(path)) {
        return add_single_watch(watcher, path);
    }
    
    if (add_single_watch(watcher, path) == -1) {
        return -1;
    }
    
    DIR *dir = opendir(path);
    if (dir == NULL) {
        perror("opendir");
        return -1;
    }
    
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        
        char full_path[MAX_PATH_LEN];
        snprintf(full_path, MAX_PATH_LEN, "%s/%s", path, entry->d_name);
        
        struct stat statbuf;
        if (stat(full_path, &statbuf) == 0 && S_ISDIR(statbuf.st_mode)) {
            if (add_watch_recursive(watcher, full_path) == -1) {
                closedir(dir);
                return -1;
            }
        }
    }
    
    closedir(dir);
    return 0;
}

int watcher_init(watcher_t *watcher, logger_t *logger, const char *directory) {
    if (watcher == NULL || logger == NULL || directory == NULL) {
        return WATCHER_ERROR;
    }
    
    if (!is_directory(directory)) {
        fprintf(stderr, "Directory %s does not exist or is not a directory\n", directory);
        return WATCHER_ERROR;
    }
    
    watcher->inotify_fd = inotify_init();
    if (watcher->inotify_fd == -1) {
        perror("inotify_init");
        return WATCHER_INIT_FAILED;
    }
    
    watcher->logger = logger;
    watcher->running = false;
    
    if (strlen(directory) >= MAX_PATH_LEN) {
        fprintf(stderr, "Directory path too long\n");
        close(watcher->inotify_fd);
        return WATCHER_INIT_FAILED;
    }
    
    strncpy(watcher->watch_root, directory, MAX_PATH_LEN - 1);
    watcher->watch_root[MAX_PATH_LEN - 1] = '\0';
    
    return WATCHER_SUCCESS;
}

watcher_status_t watcher_start(watcher_t *watcher) {
    if (watcher == NULL) {
        return WATCHER_ERROR;
    }
    
    if (watcher->running) {
        return WATCHER_ALREADY_RUNNING;
    }
    
    if (add_watch_recursive(watcher, watcher->watch_root) == -1) {
        return WATCHER_ERROR;
    }
    
    watcher->running = true;
    
    if (pthread_create(&watcher->watcher_thread, NULL, watcher_thread_func, watcher) != 0) {
        perror("pthread_create");
        watcher->running = false;
        return WATCHER_ERROR;
    }
    
    return WATCHER_SUCCESS;
}

watcher_status_t watcher_stop(watcher_t *watcher) {
    if (watcher == NULL) {
        return WATCHER_ERROR;
    }
    
    if (!watcher->running) {
        return WATCHER_NOT_RUNNING;
    }
    
    watcher->running = false;
    
    if (close(watcher->inotify_fd) == -1) {
        perror("close");
        return WATCHER_ERROR;
    }
    
    if (pthread_join(watcher->watcher_thread, NULL) != 0) {
        perror("pthread_join");
        return WATCHER_ERROR;
    }
    
    return WATCHER_SUCCESS;
}

void watcher_destroy(watcher_t *watcher) {
    if (watcher == NULL) {
        return;
    }
    
    if (watcher->running) {
        watcher_stop(watcher);
    }
    
    if (watcher->inotify_fd != -1) {
        close(watcher->inotify_fd);
    }
}

void *watcher_thread_func(void *arg) {
    watcher_t *watcher = (watcher_t *)arg;
    char buffer[EVENT_BUF_LEN];
    
    printf("FileMon started monitoring: %s\n", watcher->watch_root);
    printf("Press Ctrl+C to stop monitoring\n");
    
    while (watcher->running) {
        ssize_t length = read(watcher->inotify_fd, buffer, EVENT_BUF_LEN);
        
        if (length == -1) {
            if (errno == EINTR) {
                continue;
            }
            perror("read");
            break;
        }
        
        if (length == 0) {
            continue;
        }
        
        size_t i = 0;
        while (i < (size_t)length) {
            struct inotify_event *event = (struct inotify_event *)&buffer[i];
            
            if (event->len > 0) {
                char full_path[MAX_PATH_LEN];
                int len = snprintf(full_path, MAX_PATH_LEN, "%s/%s", watcher->watch_root, event->name);
                if (len >= MAX_PATH_LEN) {
                    continue;  // Skip if path would be truncated
                }
                
                filemon_event_type_t event_type = mask_to_event_type(event->mask);
                
                log_entry_t log_entry;
                strncpy(log_entry.timestamp, get_timestamp(), TIMESTAMP_LEN - 1);
                log_entry.timestamp[TIMESTAMP_LEN - 1] = '\0';
                log_entry.pid = getpid();
                log_entry.uid = getuid();
                log_entry.event_type = event_type_to_string(event_type);
                log_entry.file_path = full_path;
                
                logger_log_event(watcher->logger, &log_entry);
                
                printf("[%s] %s: %s\n", log_entry.timestamp, 
                       log_entry.event_type, log_entry.file_path);
                
                if (event_type == EVENT_CREATE || event_type == EVENT_MODIFY) {
                    if (!is_directory(full_path)) {
                        backup_create_file(full_path, log_entry.pid, log_entry.uid);
                    }
                }
                
                if (event_type == EVENT_CREATE && (event->mask & IN_ISDIR)) {
                    add_watch_recursive(watcher, full_path);
                }
            }
            
            i += EVENT_SIZE + event->len;
        }
    }
    
    printf("FileMon stopped monitoring\n");
    return NULL;
}
