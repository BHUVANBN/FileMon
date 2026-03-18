#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <getopt.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>

#include "watcher.h"
#include "logger.h"
#include "backup.h"
#include "utils.h"

#define PID_FILE "/tmp/filemon.pid"
#define LOG_FILE "./logs/filemon.log"

static watcher_t global_watcher;
static logger_t global_logger;
static volatile sig_atomic_t shutdown_requested = 0;

static void signal_handler(int signum) {
    switch (signum) {
        case SIGINT:
        case SIGTERM:
            shutdown_requested = 1;
            printf("\nReceived signal %d, shutting down gracefully...\n", signum);
            break;
        default:
            break;
    }
}

static int setup_signal_handlers(void) {
    struct sigaction sa;
    sa.sa_handler = signal_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    
    if (sigaction(SIGINT, &sa, NULL) == -1) {
        perror("sigaction SIGINT");
        return -1;
    }
    
    if (sigaction(SIGTERM, &sa, NULL) == -1) {
        perror("sigaction SIGTERM");
        return -1;
    }
    
    return 0;
}

static int write_pid_file(void) {
    FILE *fp = fopen(PID_FILE, "w");
    if (fp == NULL) {
        perror("fopen pid file");
        return -1;
    }
    
    fprintf(fp, "%d\n", getpid());
    fclose(fp);
    return 0;
}

static void remove_pid_file(void) {
    unlink(PID_FILE);
}

static int is_daemon_running(void) {
    FILE *fp = fopen(PID_FILE, "r");
    if (fp == NULL) {
        return 0;
    }
    
    pid_t pid;
    if (fscanf(fp, "%d", &pid) != 1) {
        fclose(fp);
        return 0;
    }
    fclose(fp);
    
    if (kill(pid, 0) == 0) {
        return 1;
    }
    
    remove_pid_file();
    return 0;
}

static void print_usage(const char *program_name) {
    printf("FileMon - Real-time File Monitoring and Recovery System\n");
    printf("Usage: %s [COMMAND] [OPTIONS]\n\n", program_name);
    printf("Commands:\n");
    printf("  start <directory>   Start monitoring the specified directory\n");
    printf("  stop                Stop the running FileMon instance\n");
    printf("  recover <filename>  Recover a file from backup\n");
    printf("  status              Show FileMon status\n");
    printf("  list-backups        List all available backup files\n\n");
    printf("Options:\n");
    printf("  --daemon            Run in daemon mode (background)\n");
    printf("  --help, -h          Show this help message\n\n");
    printf("Examples:\n");
    printf("  %s start /home/user/documents\n", program_name);
    printf("  %s start /tmp --daemon\n", program_name);
    printf("  %s recover testfile_1234_567_1640995200\n", program_name);
}

static int cmd_start(const char *directory, int daemon_mode) {
    if (is_daemon_running()) {
        fprintf(stderr, "Error: FileMon is already running\n");
        return EXIT_FAILURE;
    }
    
    if (directory == NULL) {
        fprintf(stderr, "Error: Directory path is required\n");
        return EXIT_FAILURE;
    }
    
    if (!is_directory(directory)) {
        fprintf(stderr, "Error: %s is not a valid directory\n", directory);
        return EXIT_FAILURE;
    }
    
    if (daemon_mode) {
        pid_t pid = fork();
        if (pid < 0) {
            perror("fork");
            return EXIT_FAILURE;
        }
        
        if (pid > 0) {
            printf("FileMon started in background (PID: %d)\n", pid);
            return EXIT_SUCCESS;
        }
        
        if (setsid() < 0) {
            perror("setsid");
            return EXIT_FAILURE;
        }
        
        close(STDIN_FILENO);
        close(STDOUT_FILENO);
        close(STDERR_FILENO);
    }
    
    if (write_pid_file() == -1) {
        return EXIT_FAILURE;
    }
    
    if (setup_signal_handlers() == -1) {
        remove_pid_file();
        return EXIT_FAILURE;
    }
    
    create_directory("./logs");
    create_directory("./backup");
    
    if (backup_init("./backup") != 0) {
        fprintf(stderr, "Failed to initialize backup system\n");
        remove_pid_file();
        return EXIT_FAILURE;
    }
    
    if (logger_init(&global_logger, LOG_FILE) != LOG_SUCCESS) {
        fprintf(stderr, "Failed to initialize logger\n");
        remove_pid_file();
        return EXIT_FAILURE;
    }
    
    if (watcher_init(&global_watcher, &global_logger, directory) != WATCHER_SUCCESS) {
        fprintf(stderr, "Failed to initialize watcher\n");
        logger_destroy(&global_logger);
        remove_pid_file();
        return EXIT_FAILURE;
    }
    
    if (watcher_start(&global_watcher) != WATCHER_SUCCESS) {
        fprintf(stderr, "Failed to start watcher\n");
        watcher_destroy(&global_watcher);
        logger_destroy(&global_logger);
        remove_pid_file();
        return EXIT_FAILURE;
    }
    
    while (!shutdown_requested) {
        sleep(1);
    }
    
    watcher_stop(&global_watcher);
    watcher_destroy(&global_watcher);
    logger_destroy(&global_logger);
    remove_pid_file();
    
    return EXIT_SUCCESS;
}

static int cmd_stop(void) {
    if (!is_daemon_running()) {
        printf("FileMon is not running\n");
        return EXIT_SUCCESS;
    }
    
    FILE *fp = fopen(PID_FILE, "r");
    if (fp == NULL) {
        fprintf(stderr, "Error: Cannot read PID file\n");
        return EXIT_FAILURE;
    }
    
    pid_t pid;
    if (fscanf(fp, "%d", &pid) != 1) {
        fclose(fp);
        fprintf(stderr, "Error: Invalid PID file\n");
        return EXIT_FAILURE;
    }
    fclose(fp);
    
    if (kill(pid, SIGTERM) == -1) {
        perror("kill");
        return EXIT_FAILURE;
    }
    
    printf("Sent termination signal to FileMon (PID: %d)\n", pid);
    
    for (int i = 0; i < 10; i++) {
        sleep(1);
        if (kill(pid, 0) == -1) {
            printf("FileMon stopped successfully\n");
            return EXIT_SUCCESS;
        }
    }
    
    printf("FileMon did not stop gracefully, forcing termination\n");
    kill(pid, SIGKILL);
    
    return EXIT_SUCCESS;
}

static int cmd_recover(const char *filename) {
    if (filename == NULL) {
        fprintf(stderr, "Error: Filename is required\n");
        return EXIT_FAILURE;
    }
    
    if (!backup_exists(filename)) {
        fprintf(stderr, "Error: Backup file '%s' not found\n", filename);
        printf("Use 'list-backups' command to see available files\n");
        return EXIT_FAILURE;
    }
    
    char recover_path[MAX_PATH_LEN];
    const char *underscore = strrchr(filename, '_');
    if (underscore != NULL) {
        size_t len = underscore - filename;
        strncpy(recover_path, filename, len);
        recover_path[len] = '\0';
    } else {
        strncpy(recover_path, filename, MAX_PATH_LEN - 1);
        recover_path[MAX_PATH_LEN - 1] = '\0';
    }
    
    backup_status_t status = backup_recover_file(filename, recover_path);
    
    switch (status) {
        case BACKUP_SUCCESS:
            printf("File '%s' recovered successfully to '%s'\n", filename, recover_path);
            return EXIT_SUCCESS;
        case BACKUP_FILE_NOT_FOUND:
            fprintf(stderr, "Error: Backup file not found\n");
            return EXIT_FAILURE;
        case BACKUP_PERMISSION_DENIED:
            fprintf(stderr, "Error: Permission denied\n");
            return EXIT_FAILURE;
        case BACKUP_DISK_FULL:
            fprintf(stderr, "Error: Disk full\n");
            return EXIT_FAILURE;
        default:
            fprintf(stderr, "Error: Recovery failed\n");
            return EXIT_FAILURE;
    }
}

static int cmd_status(void) {
    if (is_daemon_running()) {
        printf("FileMon is running\n");
        
        FILE *fp = fopen(PID_FILE, "r");
        if (fp != NULL) {
            pid_t pid;
            if (fscanf(fp, "%d", &pid) == 1) {
                printf("PID: %d\n", pid);
            }
            fclose(fp);
        }
        
        if (file_exists(LOG_FILE)) {
            printf("Log file: %s (%ld bytes)\n", LOG_FILE, get_file_size(LOG_FILE));
        }
        
        printf("Backup directory: ./backup\n");
    } else {
        printf("FileMon is not running\n");
    }
    
    return EXIT_SUCCESS;
}

static int cmd_list_backups(void) {
    int count = backup_list_files();
    if (count < 0) {
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}

int main(int argc, char *argv[]) {
    if (argc < 2) {
        print_usage(argv[0]);
        return EXIT_FAILURE;
    }
    
    // Check for help flag first
    if (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0) {
        print_usage(argv[0]);
        return EXIT_SUCCESS;
    }
    
    const char *command = argv[1];
    int daemon_mode = 0;
    
    // Parse options after command
    static struct option long_options[] = {
        {"daemon", no_argument, 0, 'd'},
        {"help", no_argument, 0, 'h'},
        {0, 0, 0, 0}
    };
    
    int option_index = 0;
    int c;
    
    // Reset optind to start parsing after command
    optind = 2;
    
    while ((c = getopt_long(argc, argv, "dh", long_options, &option_index)) != -1) {
        switch (c) {
            case 'd':
                daemon_mode = 1;
                break;
            case 'h':
                print_usage(argv[0]);
                return EXIT_SUCCESS;
            case '?':
                return EXIT_FAILURE;
            default:
                break;
        }
    }
    
    if (strcmp(command, "start") == 0) {
        const char *directory = (optind < argc) ? argv[optind] : NULL;
        return cmd_start(directory, daemon_mode);
    } else if (strcmp(command, "stop") == 0) {
        return cmd_stop();
    } else if (strcmp(command, "recover") == 0) {
        const char *filename = (optind < argc) ? argv[optind] : NULL;
        return cmd_recover(filename);
    } else if (strcmp(command, "status") == 0) {
        return cmd_status();
    } else if (strcmp(command, "list-backups") == 0) {
        return cmd_list_backups();
    } else {
        fprintf(stderr, "Error: Unknown command '%s'\n", command);
        print_usage(argv[0]);
        return EXIT_FAILURE;
    }
}
