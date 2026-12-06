#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include "backup.h"
#include "config.h"
#include "logger.h"
#include "utils.h"
#include "watcher.h"

#define FILEMON_VERSION "3.0.1"
#define EXIT_NOT_RUNNING 3 /* same convention as "systemctl status" */
#define GC_DEFAULT_GRACE 600

/* Command-line settings; applied on top of the config file and environment. */
typedef struct {
    const char *config_path;
    bool daemon, force, gc_now;
    const char *restore_to;
    int keep, keep_days;                 /* -1 = not given */
    int initial_backup, track_processes; /* -1 = not given */
    int compress, json_log;              /* -1 = not given */
    const char *excludes[MAX_EXCLUDES];
    size_t nexcludes;
} cli_t;

static volatile sig_atomic_t shutdown_requested = 0;
static int pid_lock_fd = -1;

/* ======================================================================== */
/* PID file with a lock                                                     */
/*                                                                          */
/* The running instance holds an flock() on the PID file. The kernel drops  */
/* the lock when the process dies, so a crash never leaves a stale lock.    */
/* ======================================================================== */

/* PID of the running instance (0 if none); its watched folders go to roots. */
static pid_t running_instance(const char *pid_file, char *roots, size_t roots_len) {
    if (roots && roots_len) roots[0] = '\0';
    int fd = open(pid_file, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    if (flock(fd, LOCK_SH | LOCK_NB) == 0) {
        close(fd);
        return 0;
    }
    char buf[MAX_PATH_LEN * 4];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return 0;
    buf[n] = '\0';
    pid_t pid = (pid_t)strtol(buf, NULL, 10);
    char *nl = strchr(buf, '\n');
    if (roots && roots_len && nl) snprintf(roots, roots_len, "%s", nl + 1);
    return pid > 0 ? pid : 0;
}

/* 0 = acquired, 1 = already running, -1 = error. */
static int acquire_pid_file(const char *pid_file, char *const *roots, size_t nroots) {
    int fd = open(pid_file, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) {
        fprintf(stderr, "Cannot open PID file %s: %s\n", pid_file, strerror(errno));
        return -1;
    }
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        int e = errno;
        close(fd);
        return e == EWOULDBLOCK ? 1 : -1;
    }
    char buf[MAX_PATH_LEN * 4];
    size_t len = (size_t)snprintf(buf, sizeof(buf), "%d\n", (int)getpid());
    for (size_t i = 0; i < nroots && len < sizeof(buf); i++) {
        len += (size_t)snprintf(buf + len, sizeof(buf) - len, "%s\n", roots[i]);
    }
    if (len > sizeof(buf)) len = sizeof(buf);
    if (ftruncate(fd, 0) != 0 || write(fd, buf, len) != (ssize_t)len) {
        fprintf(stderr, "Cannot write PID file %s: %s\n", pid_file, strerror(errno));
        close(fd);
        return -1;
    }
    pid_lock_fd = fd;
    return 0;
}

static void release_pid_file(const char *pid_file) {
    if (pid_lock_fd >= 0) {
        unlink(pid_file);
        close(pid_lock_fd);
        pid_lock_fd = -1;
    }
}

/* ======================================================================== */
/* Signals                                                                  */
/* ======================================================================== */

static void signal_handler(int signum) {
    (void)signum;
    shutdown_requested = 1; /* only async-signal-safe work in a handler */
}

static int setup_signal_handlers(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = signal_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0; /* no SA_RESTART: poll() returns EINTR so we stop at once */
    int sigs[] = { SIGINT, SIGTERM, SIGHUP };
    for (size_t i = 0; i < sizeof(sigs) / sizeof(sigs[0]); i++) {
        if (sigaction(sigs[i], &sa, NULL) == -1) {
            perror("sigaction");
            return -1;
        }
    }
    signal(SIGPIPE, SIG_IGN);
    return 0;
}

/* ======================================================================== */
/* Help                                                                     */
/* ======================================================================== */

static void print_usage(const char *prog) {
    printf(
        "FileMon %s - automatic versioned backups of the folders you work in\n"
        "\n"
        "Usage: %s <command> [arguments] [options]\n"
        "\n"
        "Commands:\n"
        "  start [folder...]       Start watching the folders (or the 'watch' entries of the config file)\n"
        "  stop                    Stop the running FileMon\n"
        "  status                  Is it running, what does it watch, any alert?\n"
        "  list [file]             List all backups, or the versions of one file\n"
        "  recover <backup-name>   Restore a version to where the file was\n"
        "  stats                   Summary: files protected, versions, space used, alerts\n"
        "  verify                  Check every stored backup against its checksum\n"
        "  gc                      Delete stored content no version needs any more\n"
        "  clear-alert             Clear a suspicious-activity alert after checking your files\n"
        "  config                  Show the effective configuration\n"
        "\n"
        "Options for start:\n"
        "  -d, --daemon            Run in the background\n"
        "  -k, --keep <N>          Versions to keep per file (default 10, 0 = unlimited)\n"
        "      --keep-days <N>     Also delete versions older than N days (default 0 = never)\n"
        "  -e, --exclude <pattern> Ignore files/folders whose name matches, e.g. '*.swp' (repeatable)\n"
        "  -i, --initial-backup    Back up every existing file at start\n"
        "      --no-compress       Store backups uncompressed\n"
        "      --json-log          Write the log as JSON lines\n"
        "      --track-processes   Log which program changed each file (needs root, uses fanotify)\n"
        "\n"
        "Options for recover:\n"
        "  -t, --to <path>         Restore somewhere else (a file path or a folder)\n"
        "  -f, --force             Overwrite the destination if it exists\n"
        "\n"
        "Options for gc:\n"
        "      --now               Don't wait the 10-minute safety period (use only when FileMon is stopped)\n"
        "\n"
        "General:\n"
        "  -c, --config <file>     Config file (default ~/.config/filemon/config)\n"
        "  -h, --help              Show this help\n"
        "  -V, --version           Show the version\n"
        "\n"
        "Environment: FILEMON_CONFIG, FILEMON_BACKUP_DIR, FILEMON_LOG_DIR\n"
        "\n"
        "Examples:\n"
        "  %s start ~/Documents ~/code --daemon --exclude node_modules --exclude '*.swp'\n"
        "  %s list ~/Documents/report.txt\n"
        "  %s recover 'report.txt~f90ca9d20dcd91c0~20261127T053212.741095Z'\n",
        FILEMON_VERSION, prog, prog, prog, prog);
}

/* ======================================================================== */
/* start / stop / status                                                    */
/* ======================================================================== */

static void redirect_std_streams(void) {
    int fd = open("/dev/null", O_RDWR | O_CLOEXEC);
    if (fd >= 0) {
        dup2(fd, STDIN_FILENO);
        dup2(fd, STDOUT_FILENO);
        dup2(fd, STDERR_FILENO);
        if (fd > STDERR_FILENO) close(fd);
    }
}

static int create_storage(config_t *cfg) {
    char resolved[PATH_MAX];
    char *dirs[] = { cfg->backup_dir, cfg->log_dir };
    for (size_t i = 0; i < 2; i++) {
        if (mkdir_p(dirs[i], 0700) != 0) {
            fprintf(stderr, "Cannot create %s: %s\n", dirs[i], strerror(errno));
            return -1;
        }
        if (realpath(dirs[i], resolved) == NULL || copy_string(dirs[i], MAX_PATH_LEN, resolved) != 0) {
            fprintf(stderr, "Cannot resolve %s\n", dirs[i]);
            return -1;
        }
    }
    /* Only the log file moves with the canonical log folder; the PID file
     * location must stay exactly what every other command computes. */
    if (path_join(cfg->log_file, sizeof(cfg->log_file), cfg->log_dir, "filemon.log") != 0) return -1;
    char pid_dir[MAX_PATH_LEN];
    copy_string(pid_dir, sizeof(pid_dir), cfg->pid_file);
    *strrchr(pid_dir, '/') = '\0';
    if (mkdir_p(pid_dir, 0700) != 0) {
        fprintf(stderr, "Cannot create %s: %s\n", pid_dir, strerror(errno));
        return -1;
    }
    return 0;
}

static int cmd_start(config_t *cfg, const cli_t *cli) {
    if (cfg->nwatch_dirs == 0) {
        fprintf(stderr, "Error: no folder to watch. Give one (filemon start ~/Documents) or add\n"
                        "'watch = ~/Documents' to the config file.\n");
        return EXIT_FAILURE;
    }

    /* Canonical paths for every folder. */
    char *roots[MAX_WATCH_DIRS];
    size_t nroots = 0;
    for (size_t i = 0; i < cfg->nwatch_dirs; i++) {
        char resolved[PATH_MAX];
        if (realpath(cfg->watch_dirs[i], resolved) == NULL || !is_directory(resolved)) {
            fprintf(stderr, "Error: %s is not an existing folder\n", cfg->watch_dirs[i]);
            for (size_t j = 0; j < nroots; j++) free(roots[j]);
            return EXIT_FAILURE;
        }
        roots[nroots++] = safe_strdup(resolved);
    }

    int rc = EXIT_FAILURE;
    if (create_storage(cfg) != 0) goto out;

    for (size_t i = 0; i < nroots; i++) {
        if (path_is_within(roots[i], cfg->backup_dir) || path_is_within(roots[i], cfg->log_dir)) {
            fprintf(stderr, "Error: %s is inside FileMon's own storage; pick another folder\n", roots[i]);
            goto out;
        }
    }

    pid_t other = running_instance(cfg->pid_file, NULL, 0);
    if (other > 0) {
        fprintf(stderr, "Error: FileMon is already running (PID %d). Stop it first: filemon stop\n", (int)other);
        goto out;
    }

    store_options_t sopts = { cfg->keep, cfg->keep_days, cfg->compress, cfg->max_file_size, cfg->alert_hold_hours };
    if (backup_open(cfg->backup_dir, &sopts, true) != 0) goto out;

    /* In daemon mode the parent waits on this pipe until the child reports
     * that it is really watching, so start-up errors are never lost. */
    int ready_pipe[2] = { -1, -1 };
    if (cli->daemon) {
        if (pipe(ready_pipe) != 0) {
            perror("pipe");
            goto out;
        }
        fflush(NULL);
        pid_t pid = fork(); /* before any thread is created */
        if (pid < 0) {
            perror("fork");
            goto out;
        }
        if (pid > 0) {
            close(ready_pipe[1]);
            char ok = 0;
            ssize_t n;
            do {
                n = read(ready_pipe[0], &ok, 1);
            } while (n < 0 && errno == EINTR);
            close(ready_pipe[0]);
            if (n == 1 && ok == '1') {
                printf("FileMon started in the background (PID %d)\n", (int)pid);
                for (size_t i = 0; i < nroots; i++) printf("Watching: %s\n", roots[i]);
                printf("Log:      %s\n", cfg->log_file);
                rc = EXIT_SUCCESS;
            } else {
                fprintf(stderr, "FileMon failed to start (see messages above)\n");
            }
            goto out;
        }
        close(ready_pipe[0]);
        if (setsid() < 0) _exit(EXIT_FAILURE);
    }

    int lock = acquire_pid_file(cfg->pid_file, roots, nroots);
    if (lock != 0) {
        if (lock == 1) fprintf(stderr, "Error: FileMon is already running\n");
        goto out;
    }
    if (setup_signal_handlers() != 0) {
        release_pid_file(cfg->pid_file);
        goto out;
    }

    logger_options_t lopts = { cfg->log_json, cfg->log_max_size, cfg->log_keep, !cli->daemon };
    logger_t logger;
    if (logger_init(&logger, cfg->log_file, &lopts) != LOG_SUCCESS) {
        release_pid_file(cfg->pid_file);
        goto out;
    }

    watcher_options_t wopts = {
        cfg->initial_backup, cfg->track_processes, cfg->alerts, cfg->alert_window,
        cfg->alert_mass_changes, cfg->alert_encrypted_files, cfg->alert_command, 3600
    };
    watcher_t watcher;
    if (watcher_init(&watcher, &logger, &wopts) != WATCHER_SUCCESS) {
        watcher_destroy(&watcher);
        logger_destroy(&logger);
        release_pid_file(cfg->pid_file);
        goto out;
    }
    /* Never watch our own files: writing the log would trigger an event,
     * which writes the log... forever. */
    watcher_exclude_dir(&watcher, cfg->backup_dir);
    watcher_exclude_dir(&watcher, cfg->log_dir);
    for (size_t i = 0; i < cfg->nexcludes; i++) watcher_exclude_pattern(&watcher, cfg->excludes[i]);
    for (size_t i = 0; i < nroots; i++) watcher_add_root(&watcher, roots[i]);

    int ndirs = watcher_start(&watcher);
    if (ndirs < 0) {
        fprintf(stderr, "Error: could not start watching\n");
        watcher_destroy(&watcher);
        logger_destroy(&logger);
        release_pid_file(cfg->pid_file);
        goto out;
    }

    for (size_t i = 0; i < nroots; i++) {
        char detail[200];
        snprintf(detail, sizeof(detail), "pid %d, version %s, %d folder(s) in total, keep %u version(s)%s%s",
                 (int)getpid(), FILEMON_VERSION, ndirs, cfg->keep,
                 cfg->track_processes ? ", tracking processes" : "",
                 backup_retention_paused() ? ", ALERT ACTIVE: old versions are being kept" : "");
        logger_log(&logger, "STARTED", roots[i], detail);
    }

    if (cli->daemon) {
        if (chdir("/") != 0) { /* not fatal: all paths are absolute */ }
        redirect_std_streams();
        ssize_t w = write(ready_pipe[1], "1", 1);
        (void)w;
        close(ready_pipe[1]);
    } else {
        printf("FileMon is watching %d folder%s under:\n", ndirs, ndirs == 1 ? "" : "s");
        for (size_t i = 0; i < nroots; i++) printf("  %s\n", roots[i]);
        printf("Backups: %s\nLog:     %s\nPress Ctrl+C to stop.\n\n", cfg->backup_dir, cfg->log_file);
        fflush(stdout);
    }

    int run = watcher_run(&watcher, &shutdown_requested);

    for (size_t i = 0; i < nroots; i++) logger_log(&logger, "STOPPED", roots[i], NULL);
    watcher_destroy(&watcher);
    logger_destroy(&logger);
    release_pid_file(cfg->pid_file);
    if (!cli->daemon) printf("FileMon stopped.\n");
    rc = run == 0 ? EXIT_SUCCESS : EXIT_FAILURE;

out:
    for (size_t i = 0; i < nroots; i++) free(roots[i]);
    return rc;
}

static void sleep_ms(long ms) {
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
}

static int cmd_stop(const config_t *cfg) {
    pid_t pid = running_instance(cfg->pid_file, NULL, 0);
    if (pid == 0) {
        printf("FileMon is not running\n");
        return EXIT_SUCCESS;
    }
    if (kill(pid, SIGTERM) == -1) {
        fprintf(stderr, "Cannot stop FileMon (PID %d): %s\n", (int)pid, strerror(errno));
        return EXIT_FAILURE;
    }
    for (int i = 0; i < 100; i++) { /* the lock disappears when it has exited */
        if (running_instance(cfg->pid_file, NULL, 0) == 0) {
            printf("FileMon stopped (PID %d)\n", (int)pid);
            return EXIT_SUCCESS;
        }
        sleep_ms(100);
    }
    fprintf(stderr, "FileMon (PID %d) did not stop within 10 s, forcing it\n", (int)pid);
    kill(pid, SIGKILL);
    return EXIT_FAILURE;
}

static int cmd_status(const config_t *cfg) {
    char roots[MAX_PATH_LEN * 4];
    pid_t pid = running_instance(cfg->pid_file, roots, sizeof(roots));

    if (pid > 0) {
        printf("FileMon is running\n");
        printf("  PID:      %d\n", (int)pid);
        for (char *line = strtok(roots, "\n"); line; line = strtok(NULL, "\n")) {
            printf("  Watching: %s\n", line);
        }
    } else {
        printf("FileMon is not running\n");
    }
    printf("  Backups:  %s\n", cfg->backup_dir);
    off_t size = get_file_size(cfg->log_file);
    if (size >= 0) printf("  Log:      %s (%lld bytes)\n", cfg->log_file, (long long)size);
    else printf("  Log:      %s\n", cfg->log_file);
    printf("  Config:   %s\n", cfg->config_file[0] ? cfg->config_file : "(none, using defaults)");

    store_options_t sopts = { cfg->keep, cfg->keep_days, cfg->compress, cfg->max_file_size, cfg->alert_hold_hours };
    backup_open(cfg->backup_dir, &sopts, false);
    char reason[512];
    time_t when;
    if (backup_alert_get(reason, sizeof(reason), &when)) {
        char ts[TIMESTAMP_LEN];
        format_timestamp(when, ts, sizeof(ts));
        printf("\n  ALERT since %s: %s\n", ts, reason);
        printf("  Check your files, then run: filemon clear-alert\n");
    }
    return pid > 0 ? EXIT_SUCCESS : EXIT_NOT_RUNNING;
}

/* ======================================================================== */
/* Store commands                                                           */
/* ======================================================================== */

static void open_store_readonly(const config_t *cfg) {
    store_options_t sopts = { cfg->keep, cfg->keep_days, cfg->compress, cfg->max_file_size, cfg->alert_hold_hours };
    backup_open(cfg->backup_dir, &sopts, false);
}

static int cmd_list(const config_t *cfg, const char *file) {
    open_store_readonly(cfg);
    char filter[MAX_PATH_LEN];
    if (file != NULL && make_absolute(file, filter, sizeof(filter)) != 0) {
        fprintf(stderr, "Error: cannot resolve %s\n", file);
        return EXIT_FAILURE;
    }
    return backup_list(file ? filter : NULL) < 0 ? EXIT_FAILURE : EXIT_SUCCESS;
}

static int cmd_recover(const config_t *cfg, const cli_t *cli, const char *name) {
    if (name == NULL) {
        fprintf(stderr, "Error: please give a backup name (see: filemon list)\n");
        return EXIT_FAILURE;
    }
    open_store_readonly(cfg);
    char restored[MAX_PATH_LEN];
    backup_status_t s = backup_restore(name, cli->restore_to, cli->force, restored, sizeof(restored));
    switch (s) {
        case BACKUP_SUCCESS: {
            char shown[MAX_PATH_LEN];
            printf("Restored %s\n      -> %s\n", name, display_name(restored, shown, sizeof(shown)));
            return EXIT_SUCCESS;
        }
        case BACKUP_INVALID_NAME:
            fprintf(stderr, "Error: '%s' is not a valid backup name (copy it from: filemon list)\n", name);
            return EXIT_FAILURE;
        case BACKUP_FILE_NOT_FOUND:
            fprintf(stderr, "Error: backup '%s' not found (see: filemon list)\n", name);
            return EXIT_FAILURE;
        case BACKUP_DESTINATION_EXISTS:
            fprintf(stderr, "Error: the destination already exists. Use --force to overwrite it,\n"
                            "or --to <path> to restore somewhere else.\n");
            return EXIT_FAILURE;
        case BACKUP_CONTENT_MISSING:
            fprintf(stderr, "Error: the stored content of this backup is missing; nothing was changed.\n"
                            "Try another version, and run 'filemon verify'.\n");
            return EXIT_FAILURE;
        case BACKUP_CORRUPT:
            fprintf(stderr, "Error: this backup is damaged (checksum mismatch); nothing was changed.\n"
                            "Try an older version, and run 'filemon verify'.\n");
            return EXIT_FAILURE;
        default:
            fprintf(stderr, "Error: restore failed: %s\n", backup_status_str(s));
            return EXIT_FAILURE;
    }
}

static int cmd_verify(const config_t *cfg) {
    open_store_readonly(cfg);
    int problems = backup_verify();
    return problems == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}

static int cmd_gc(const config_t *cfg, const cli_t *cli) {
    open_store_readonly(cfg);
    unsigned pruned = backup_prune_all();
    unsigned long long freed = 0;
    int removed = backup_gc(cli->gc_now ? 0 : GC_DEFAULT_GRACE, &freed);
    if (removed < 0) {
        fprintf(stderr, "Error: some version records are unreadable; nothing was deleted. Run 'filemon verify'.\n");
        return EXIT_FAILURE;
    }
    printf("Removed %u old version(s) and %d unused stored object(s), freed %.1f MB\n",
           pruned, removed, (double)freed / (1024.0 * 1024.0));
    if (backup_retention_paused()) {
        printf("Note: an alert is active, so old versions were kept. See: filemon status\n");
    }
    return EXIT_SUCCESS;
}

static int cmd_clear_alert(const config_t *cfg) {
    open_store_readonly(cfg);
    char reason[512];
    if (!backup_alert_get(reason, sizeof(reason), NULL)) {
        printf("No alert is active\n");
        return EXIT_SUCCESS;
    }
    if (backup_alert_clear() != 0) {
        fprintf(stderr, "Error: cannot clear the alert: %s\n", strerror(errno));
        return EXIT_FAILURE;
    }
    printf("Alert cleared (%s). Normal clean-up of old versions resumes.\n", reason);
    return EXIT_SUCCESS;
}

/* ======================================================================== */
/* main                                                                     */
/* ======================================================================== */

enum {
    OPT_KEEP_DAYS = 256, OPT_NO_COMPRESS, OPT_JSON_LOG, OPT_TRACK, OPT_NOW
};

int main(int argc, char *argv[]) {
    cli_t cli;
    memset(&cli, 0, sizeof(cli));
    cli.keep = cli.keep_days = cli.initial_backup = cli.track_processes = cli.compress = cli.json_log = -1;

    static const struct option long_options[] = {
        {"config",          required_argument, 0, 'c'},
        {"daemon",          no_argument,       0, 'd'},
        {"keep",            required_argument, 0, 'k'},
        {"keep-days",       required_argument, 0, OPT_KEEP_DAYS},
        {"exclude",         required_argument, 0, 'e'},
        {"initial-backup",  no_argument,       0, 'i'},
        {"no-compress",     no_argument,       0, OPT_NO_COMPRESS},
        {"json-log",        no_argument,       0, OPT_JSON_LOG},
        {"track-processes", no_argument,       0, OPT_TRACK},
        {"to",              required_argument, 0, 't'},
        {"force",           no_argument,       0, 'f'},
        {"now",             no_argument,       0, OPT_NOW},
        {"help",            no_argument,       0, 'h'},
        {"version",         no_argument,       0, 'V'},
        {0, 0, 0, 0}
    };

    int c;
    unsigned u;
    while ((c = getopt_long(argc, argv, "c:dk:e:it:fhV", long_options, NULL)) != -1) {
        switch (c) {
            case 'c': cli.config_path = optarg; break;
            case 'd': cli.daemon = true; break;
            case 'i': cli.initial_backup = 1; break;
            case 'f': cli.force = true; break;
            case 't': cli.restore_to = optarg; break;
            case OPT_NO_COMPRESS: cli.compress = 0; break;
            case OPT_JSON_LOG: cli.json_log = 1; break;
            case OPT_TRACK: cli.track_processes = 1; break;
            case OPT_NOW: cli.gc_now = true; break;
            case 'k':
            case OPT_KEEP_DAYS:
                if (parse_uint(optarg, &u) != 0) {
                    fprintf(stderr, "Error: --%s expects a whole number\n", c == 'k' ? "keep" : "keep-days");
                    return EXIT_FAILURE;
                }
                if (c == 'k') cli.keep = (int)u; else cli.keep_days = (int)u;
                break;
            case 'e':
                if (cli.nexcludes == MAX_EXCLUDES) {
                    fprintf(stderr, "Error: too many --exclude patterns\n");
                    return EXIT_FAILURE;
                }
                cli.excludes[cli.nexcludes++] = optarg;
                break;
            case 'h': print_usage(argv[0]); return EXIT_SUCCESS;
            case 'V': printf("filemon %s\n", FILEMON_VERSION); return EXIT_SUCCESS;
            default:
                fprintf(stderr, "Run '%s --help' for usage.\n", argv[0]);
                return EXIT_FAILURE;
        }
    }

    if (optind >= argc) {
        print_usage(argv[0]);
        return EXIT_FAILURE;
    }
    const char *command = argv[optind];
    char **args = argv + optind + 1;
    int nargs = argc - optind - 1;
    bool is_start = strcmp(command, "start") == 0;
    if (!is_start && nargs > 1) {
        fprintf(stderr, "Error: unexpected argument '%s'\n", args[1]);
        return EXIT_FAILURE;
    }

    /* defaults -> config file -> environment -> command line */
    config_t cfg;
    config_defaults(&cfg);
    if (config_load(&cfg, cli.config_path) != 0) {
        config_free(&cfg);
        return EXIT_FAILURE;
    }
    config_apply_env(&cfg);
    if (cli.keep >= 0) cfg.keep = (unsigned)cli.keep;
    if (cli.keep_days >= 0) cfg.keep_days = (unsigned)cli.keep_days;
    if (cli.initial_backup >= 0) cfg.initial_backup = cli.initial_backup;
    if (cli.track_processes >= 0) cfg.track_processes = cli.track_processes;
    if (cli.compress >= 0) cfg.compress = cli.compress;
    if (cli.json_log >= 0) cfg.log_json = cli.json_log;
    for (size_t i = 0; i < cli.nexcludes; i++) {
        if (config_add_exclude(&cfg, cli.excludes[i]) != 0) {
            config_free(&cfg);
            return EXIT_FAILURE;
        }
    }
    if (is_start && nargs > 0) {
        /* Folders on the command line replace the config file's list. */
        for (size_t i = 0; i < cfg.nwatch_dirs; i++) free(cfg.watch_dirs[i]);
        cfg.nwatch_dirs = 0;
        for (int i = 0; i < nargs; i++) {
            if (config_add_watch(&cfg, args[i]) != 0) {
                config_free(&cfg);
                return EXIT_FAILURE;
            }
        }
    }
    if (config_finalize(&cfg) != 0) {
        fprintf(stderr, "Error: storage paths are too long\n");
        config_free(&cfg);
        return EXIT_FAILURE;
    }

    const char *arg = nargs > 0 ? args[0] : NULL;
    int rc;
    if (is_start)                                                      rc = cmd_start(&cfg, &cli);
    else if (!strcmp(command, "stop"))                                 rc = cmd_stop(&cfg);
    else if (!strcmp(command, "status"))                               rc = cmd_status(&cfg);
    else if (!strcmp(command, "list") || !strcmp(command, "list-backups")) rc = cmd_list(&cfg, arg);
    else if (!strcmp(command, "recover") || !strcmp(command, "restore"))  rc = cmd_recover(&cfg, &cli, arg);
    else if (!strcmp(command, "stats"))                                rc = (open_store_readonly(&cfg), backup_stats() == 0 ? EXIT_SUCCESS : EXIT_FAILURE);
    else if (!strcmp(command, "verify"))                               rc = cmd_verify(&cfg);
    else if (!strcmp(command, "gc"))                                   rc = cmd_gc(&cfg, &cli);
    else if (!strcmp(command, "clear-alert"))                          rc = cmd_clear_alert(&cfg);
    else if (!strcmp(command, "config"))                               { config_print(&cfg); rc = EXIT_SUCCESS; }
    else {
        fprintf(stderr, "Error: unknown command '%s'. Run '%s --help' for usage.\n", command, argv[0]);
        rc = EXIT_FAILURE;
    }
    config_free(&cfg);
    return rc;
}
