#define _GNU_SOURCE

#include "config.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char *home_dir(void) {
    const char *home = getenv("HOME");
    if (home != NULL && home[0] == '/') {
        return home;
    }
    struct passwd *pw = getpwuid(getuid());
    return pw ? pw->pw_dir : NULL;
}

int expand_path(const char *in, char *out, size_t out_len) {
    char tmp[MAX_PATH_LEN];
    if (in[0] == '~' && (in[1] == '/' || in[1] == '\0')) {
        const char *home = home_dir();
        if (home == NULL) {
            return -1;
        }
        if (snprintf(tmp, sizeof(tmp), "%s%s", home, in + 1) >= (int)sizeof(tmp)) {
            return -1;
        }
    } else if (copy_string(tmp, sizeof(tmp), in) != 0) {
        return -1;
    }

    if (make_absolute(tmp, out, out_len) == 0) {
        return 0;
    }
    /* Does not exist yet: build an absolute path without resolving it. */
    if (tmp[0] == '/') {
        return copy_string(out, out_len, tmp);
    }
    char cwd[MAX_PATH_LEN];
    if (getcwd(cwd, sizeof(cwd)) == NULL) {
        return -1;
    }
    return path_join(out, out_len, cwd, tmp);
}

int parse_size(const char *s, unsigned long long *out) {
    char *end;
    errno = 0;
    unsigned long long v = strtoull(s, &end, 10);
    if (errno != 0 || end == s || s[0] == '-') {
        return -1;
    }
    unsigned long long mult = 1;
    switch (toupper((unsigned char)*end)) {
        case '\0': break;
        case 'K': mult = 1ULL << 10; end++; break;
        case 'M': mult = 1ULL << 20; end++; break;
        case 'G': mult = 1ULL << 30; end++; break;
        case 'T': mult = 1ULL << 40; end++; break;
        default: return -1;
    }
    if (toupper((unsigned char)*end) == 'B') {
        end++;
    }
    if (*end != '\0' || (v != 0 && mult > ULLONG_MAX / v)) {
        return -1;
    }
    *out = v * mult;
    return 0;
}

int parse_bool(const char *s, bool *out) {
    if (!strcasecmp(s, "yes") || !strcasecmp(s, "true") || !strcasecmp(s, "on") || !strcmp(s, "1")) {
        *out = true;
        return 0;
    }
    if (!strcasecmp(s, "no") || !strcasecmp(s, "false") || !strcasecmp(s, "off") || !strcmp(s, "0")) {
        *out = false;
        return 0;
    }
    return -1;
}

int parse_uint(const char *s, unsigned *out) {
    char *end;
    errno = 0;
    unsigned long v = strtoul(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0' || s[0] == '-' || v > 100000000UL) {
        return -1;
    }
    *out = (unsigned)v;
    return 0;
}

void config_defaults(config_t *cfg) {
    memset(cfg, 0, sizeof(*cfg));

    char state[MAX_PATH_LEN] = "";
    const char *xdg_state = getenv("XDG_STATE_HOME");
    const char *home = home_dir();
    if (xdg_state != NULL && xdg_state[0] == '/') {
        snprintf(state, sizeof(state), "%s/filemon", xdg_state);
    } else if (home != NULL) {
        snprintf(state, sizeof(state), "%s/.local/state/filemon", home);
    } else {
        snprintf(state, sizeof(state), "/tmp/filemon-%d", (int)getuid());
    }
    path_join(cfg->backup_dir, sizeof(cfg->backup_dir), state, "backup");
    path_join(cfg->log_dir, sizeof(cfg->log_dir), state, "logs");

    cfg->keep = 10;
    cfg->keep_days = 0;
    cfg->compress = true;
    cfg->max_file_size = 1ULL << 30; /* 1 GiB */

    cfg->log_json = false;
    cfg->log_max_size = 10ULL << 20; /* 10 MiB */
    cfg->log_keep = 5;

    cfg->alerts = true;
    cfg->alert_window = 60;
    cfg->alert_mass_changes = 500;
    cfg->alert_encrypted_files = 10;
    cfg->alert_hold_hours = 24;
}

int config_add_watch(config_t *cfg, const char *dir) {
    if (cfg->nwatch_dirs == MAX_WATCH_DIRS) {
        fprintf(stderr, "Error: at most %d folders can be watched\n", MAX_WATCH_DIRS);
        return -1;
    }
    char abs[MAX_PATH_LEN];
    if (expand_path(dir, abs, sizeof(abs)) != 0) {
        fprintf(stderr, "Error: invalid folder '%s'\n", dir);
        return -1;
    }
    cfg->watch_dirs[cfg->nwatch_dirs++] = safe_strdup(abs);
    return 0;
}

int config_add_exclude(config_t *cfg, const char *pattern) {
    if (cfg->nexcludes == MAX_EXCLUDES) {
        fprintf(stderr, "Error: at most %d exclude patterns\n", MAX_EXCLUDES);
        return -1;
    }
    cfg->excludes[cfg->nexcludes++] = safe_strdup(pattern);
    return 0;
}

static char *trim(char *s) {
    while (isspace((unsigned char)*s)) s++;
    char *end = s + strlen(s);
    while (end > s && isspace((unsigned char)end[-1])) end--;
    *end = '\0';
    /* Allow optional quotes around the value. */
    size_t n = strlen(s);
    if (n >= 2 && ((s[0] == '"' && s[n - 1] == '"') || (s[0] == '\'' && s[n - 1] == '\''))) {
        s[n - 1] = '\0';
        s++;
    }
    return s;
}

static int set_key(config_t *cfg, const char *key, const char *value) {
    bool b;
    if (!strcmp(key, "watch"))               return config_add_watch(cfg, value);
    if (!strcmp(key, "exclude"))             return config_add_exclude(cfg, value);
    if (!strcmp(key, "backup_dir"))          return expand_path(value, cfg->backup_dir, sizeof(cfg->backup_dir));
    if (!strcmp(key, "log_dir"))             return expand_path(value, cfg->log_dir, sizeof(cfg->log_dir));
    if (!strcmp(key, "keep"))                return parse_uint(value, &cfg->keep);
    if (!strcmp(key, "keep_days"))           return parse_uint(value, &cfg->keep_days);
    if (!strcmp(key, "max_file_size"))       return parse_size(value, &cfg->max_file_size);
    if (!strcmp(key, "log_max_size"))        return parse_size(value, &cfg->log_max_size);
    if (!strcmp(key, "log_keep"))            return parse_uint(value, &cfg->log_keep);
    if (!strcmp(key, "alert_window"))        return parse_uint(value, &cfg->alert_window);
    if (!strcmp(key, "alert_mass_changes"))  return parse_uint(value, &cfg->alert_mass_changes);
    if (!strcmp(key, "alert_encrypted_files")) return parse_uint(value, &cfg->alert_encrypted_files);
    if (!strcmp(key, "alert_hold"))          return parse_uint(value, &cfg->alert_hold_hours);
    if (!strcmp(key, "alert_command"))       return copy_string(cfg->alert_command, sizeof(cfg->alert_command), value);
    if (!strcmp(key, "log_format")) {
        if (!strcmp(value, "json")) { cfg->log_json = true; return 0; }
        if (!strcmp(value, "text")) { cfg->log_json = false; return 0; }
        return -1;
    }
    if (!strcmp(key, "compress") || !strcmp(key, "initial_backup") ||
        !strcmp(key, "track_processes") || !strcmp(key, "alerts")) {
        if (parse_bool(value, &b) != 0) return -1;
        if (!strcmp(key, "compress"))        cfg->compress = b;
        if (!strcmp(key, "initial_backup"))  cfg->initial_backup = b;
        if (!strcmp(key, "track_processes")) cfg->track_processes = b;
        if (!strcmp(key, "alerts"))          cfg->alerts = b;
        return 0;
    }
    return -2; /* unknown key */
}

int config_load(config_t *cfg, const char *path) {
    char chosen[MAX_PATH_LEN];
    bool must_exist = (path != NULL);

    if (path == NULL) {
        path = getenv("FILEMON_CONFIG");
        must_exist = (path != NULL && *path != '\0');
    }
    if (path != NULL && *path != '\0') {
        if (expand_path(path, chosen, sizeof(chosen)) != 0) {
            fprintf(stderr, "Error: invalid config path '%s'\n", path);
            return -1;
        }
    } else {
        const char *xdg = getenv("XDG_CONFIG_HOME");
        const char *home = home_dir();
        if (xdg != NULL && xdg[0] == '/') {
            snprintf(chosen, sizeof(chosen), "%s/filemon/config", xdg);
        } else if (home != NULL) {
            snprintf(chosen, sizeof(chosen), "%s/.config/filemon/config", home);
        } else {
            return 0;
        }
    }

    FILE *f = fopen(chosen, "re");
    if (f == NULL) {
        if (!must_exist && errno == ENOENT) {
            return 0;
        }
        fprintf(stderr, "Error: cannot read config file %s: %s\n", chosen, strerror(errno));
        return -1;
    }

    char *line = NULL;
    size_t cap = 0;
    int lineno = 0, rc = 0;
    while (getline(&line, &cap, f) > 0) {
        lineno++;
        char *s = trim(line);
        if (*s == '\0' || *s == '#' || *s == ';') {
            continue;
        }
        char *eq = strchr(s, '=');
        if (eq == NULL) {
            fprintf(stderr, "%s:%d: expected 'key = value'\n", chosen, lineno);
            rc = -1;
            continue;
        }
        *eq = '\0';
        char *key = trim(s);
        char *value = trim(eq + 1);
        int r = set_key(cfg, key, value);
        if (r == -2) {
            fprintf(stderr, "%s:%d: unknown setting '%s'\n", chosen, lineno, key);
            rc = -1;
        } else if (r != 0) {
            fprintf(stderr, "%s:%d: invalid value '%s' for '%s'\n", chosen, lineno, value, key);
            rc = -1;
        }
    }
    free(line);
    fclose(f);

    copy_string(cfg->config_file, sizeof(cfg->config_file), chosen);
    return rc;
}

void config_apply_env(config_t *cfg) {
    const char *v = getenv("FILEMON_BACKUP_DIR");
    if (v != NULL && *v != '\0') {
        expand_path(v, cfg->backup_dir, sizeof(cfg->backup_dir));
    }
    v = getenv("FILEMON_LOG_DIR");
    if (v != NULL && *v != '\0') {
        expand_path(v, cfg->log_dir, sizeof(cfg->log_dir));
    }
}

int config_finalize(config_t *cfg) {
    if (path_join(cfg->log_file, sizeof(cfg->log_file), cfg->log_dir, "filemon.log") != 0) {
        return -1;
    }
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    if (runtime != NULL && runtime[0] == '/' && is_directory(runtime)) {
        return path_join(cfg->pid_file, sizeof(cfg->pid_file), runtime, "filemon.pid");
    }
    /* Fall back to the folder that holds the log folder. */
    char parent[MAX_PATH_LEN];
    copy_string(parent, sizeof(parent), cfg->log_dir);
    char *slash = strrchr(parent, '/');
    if (slash != NULL && slash != parent) {
        *slash = '\0';
    }
    return path_join(cfg->pid_file, sizeof(cfg->pid_file), parent, "filemon.pid");
}

static void print_size(const char *key, unsigned long long v) {
    if (v != 0 && v % (1ULL << 30) == 0)      printf("%-22s = %lluG\n", key, v >> 30);
    else if (v != 0 && v % (1ULL << 20) == 0) printf("%-22s = %lluM\n", key, v >> 20);
    else if (v != 0 && v % (1ULL << 10) == 0) printf("%-22s = %lluK\n", key, v >> 10);
    else                                      printf("%-22s = %llu\n", key, v);
}

void config_print(const config_t *cfg) {
    printf("# Effective FileMon configuration\n");
    printf("# config file: %s\n\n", cfg->config_file[0] ? cfg->config_file : "(none)");
    for (size_t i = 0; i < cfg->nwatch_dirs; i++) {
        printf("%-22s = %s\n", "watch", cfg->watch_dirs[i]);
    }
    for (size_t i = 0; i < cfg->nexcludes; i++) {
        printf("%-22s = %s\n", "exclude", cfg->excludes[i]);
    }
    printf("%-22s = %s\n", "backup_dir", cfg->backup_dir);
    printf("%-22s = %s\n", "log_dir", cfg->log_dir);
    printf("%-22s = %u\n", "keep", cfg->keep);
    printf("%-22s = %u\n", "keep_days", cfg->keep_days);
    printf("%-22s = %s\n", "compress", cfg->compress ? "yes" : "no");
    print_size("max_file_size", cfg->max_file_size);
    printf("%-22s = %s\n", "initial_backup", cfg->initial_backup ? "yes" : "no");
    printf("%-22s = %s\n", "track_processes", cfg->track_processes ? "yes" : "no");
    printf("%-22s = %s\n", "log_format", cfg->log_json ? "json" : "text");
    print_size("log_max_size", cfg->log_max_size);
    printf("%-22s = %u\n", "log_keep", cfg->log_keep);
    printf("%-22s = %s\n", "alerts", cfg->alerts ? "yes" : "no");
    printf("%-22s = %u\n", "alert_window", cfg->alert_window);
    printf("%-22s = %u\n", "alert_mass_changes", cfg->alert_mass_changes);
    printf("%-22s = %u\n", "alert_encrypted_files", cfg->alert_encrypted_files);
    printf("%-22s = %u\n", "alert_hold", cfg->alert_hold_hours);
    if (cfg->alert_command[0]) {
        printf("%-22s = %s\n", "alert_command", cfg->alert_command);
    }
}

void config_free(config_t *cfg) {
    for (size_t i = 0; i < cfg->nwatch_dirs; i++) free(cfg->watch_dirs[i]);
    for (size_t i = 0; i < cfg->nexcludes; i++) free(cfg->excludes[i]);
    cfg->nwatch_dirs = cfg->nexcludes = 0;
}
