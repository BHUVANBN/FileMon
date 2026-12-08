#define _GNU_SOURCE

#include "backup.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#define COPY_BUF_SIZE 65536
#define MAX_BASE_LEN 100
#define PATH_ID_LEN 16

static char store_dir[MAX_PATH_LEN] = "";
static store_options_t store_opts = { 10, 0, true, 0, 24 };

/* ======================================================================== */
/* Helpers                                                                  */
/* ======================================================================== */

static backup_status_t status_from_errno(int err) {
    switch (err) {
        case ENOENT: return BACKUP_FILE_NOT_FOUND;
        case EACCES:
        case EPERM:  return BACKUP_PERMISSION_DENIED;
        case ENOSPC:
        case EDQUOT: return BACKUP_DISK_FULL;
        default:     return BACKUP_ERROR;
    }
}

/* Like status_from_errno, but ENOENT inside our own store is an internal error. */
static backup_status_t store_error(int err) {
    backup_status_t s = status_from_errno(err);
    return s == BACKUP_FILE_NOT_FOUND ? BACKUP_ERROR : s;
}

static int sub_path(char *out, size_t len, const char *a, const char *b) {
    char tmp[MAX_PATH_LEN];
    if (path_join(tmp, sizeof(tmp), store_dir, a) != 0) return -1;
    if (b == NULL) return copy_string(out, len, tmp);
    return path_join(out, len, tmp, b);
}

static int write_all(int fd, const void *buf, size_t len) {
    const char *p = buf;
    while (len > 0) {
        ssize_t w = write(fd, p, len);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        p += w;
        len -= (size_t)w;
    }
    return 0;
}

static ssize_t read_retry(int fd, void *buf, size_t len) {
    ssize_t r;
    do {
        r = read(fd, buf, len);
    } while (r < 0 && errno == EINTR);
    return r;
}

static double entropy_of(const unsigned long long hist[256], unsigned long long total) {
    if (total == 0) return 0.0;
    double h = 0.0;
    for (int i = 0; i < 256; i++) {
        if (hist[i] == 0) continue;
        double p = (double)hist[i] / (double)total;
        h -= p * log2(p);
    }
    return h;
}

static int cmp_strings(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static void free_list(char **list, size_t n) {
    for (size_t i = 0; i < n; i++) free(list[i]);
    free(list);
}

/* Sorted list of entries in a directory (without "." and "..").
 * Names starting with a dot must be included: versions of dot-files such as
 * ".env~<id>~<stamp>" live here, and skipping them hid those versions from
 * list/stats/prune and let gc delete their content. */
static char **list_dir(const char *dir, size_t *count) {
    *count = 0;
    DIR *d = opendir(dir);
    if (d == NULL) return NULL;
    size_t cap = 0;
    char **list = NULL;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (*count == cap) {
            cap = cap ? cap * 2 : 16;
            list = safe_realloc(list, cap * sizeof(*list));
        }
        list[(*count)++] = safe_strdup(e->d_name);
    }
    closedir(d);
    if (*count > 1) qsort(list, *count, sizeof(*list), cmp_strings);
    return list;
}

static bool is_hex(const char *s, size_t n) {
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

/* Extract the path id from "<base>~<path-id>~<stamp>". */
static bool name_path_id(const char *name, char id[PATH_ID_LEN + 1]) {
    size_t n = strlen(name);
    if (n == 0 || n >= MAX_BACKUP_NAME || strchr(name, '/') != NULL) return false;
    const char *last = strrchr(name, '~');
    if (last == NULL || last == name) return false;
    const char *p = last - 1;
    while (p > name && *p != '~') p--;
    if (*p != '~' || (size_t)(last - p - 1) != PATH_ID_LEN || !is_hex(p + 1, PATH_ID_LEN)) return false;
    for (const char *s = last + 1; *s; s++) {
        if (!((*s >= '0' && *s <= '9') || *s == 'T' || *s == 'Z' || *s == '.')) return false;
    }
    if (last[1] == '\0') return false;
    memcpy(id, p + 1, PATH_ID_LEN);
    id[PATH_ID_LEN] = '\0';
    return true;
}

static int version_path(const char *name, char *out, size_t len) {
    char id[PATH_ID_LEN + 1];
    if (!name_path_id(name, id)) return -1;
    char dir[MAX_PATH_LEN];
    if (sub_path(dir, sizeof(dir), "versions", id) != 0) return -1;
    return path_join(out, len, dir, name);
}

static int object_path(const char *object, char *out, size_t len) {
    if (strlen(object) < 3 || strchr(object, '/') != NULL) return -1;
    char shard[3] = { object[0], object[1], '\0' };
    char dir[MAX_PATH_LEN];
    if (sub_path(dir, sizeof(dir), "objects", shard) != 0) return -1;
    return path_join(out, len, dir, object + 2);
}

static int hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

/* Decode a pathhex= value into out. Returns true if it was valid; out is
 * left unchanged otherwise. */
static bool decode_hex_path(const char *hex, char *out_final, size_t len) {
    char out[MAX_PATH_LEN];
    if (len > sizeof(out)) len = sizeof(out);
    size_t o = 0;
    for (; hex[0] && hex[1]; hex += 2) {
        int hi = hex_value(hex[0]), lo = hex_value(hex[1]);
        if (hi < 0 || lo < 0 || (hi == 0 && lo == 0) || o + 1 >= len) return false;
        out[o++] = (char)(hi * 16 + lo);
    }
    if (hex[0] != '\0' || o == 0) return false;
    out[o] = '\0';
    memcpy(out_final, out, o + 1);
    return true;
}

/* Parse a version file. */
static backup_status_t read_version_file(const char *path, const char *name, backup_info_t *info) {
    FILE *f = fopen(path, "re");
    if (f == NULL) return status_from_errno(errno);

    memset(info, 0, sizeof(*info));
    snprintf(info->name, sizeof(info->name), "%s", name);
    info->mode = 0644;
    info->entropy = -1.0;

    char *line = NULL;
    size_t cap = 0;
    ssize_t n;
    bool exact_path = false;
    while ((n = getline(&line, &cap, f)) > 0) {
        if (line[n - 1] == '\n') line[n - 1] = '\0';
        if (!strncmp(line, "time=", 5))         info->backup_time = (time_t)strtoll(line + 5, NULL, 10);
        else if (!strncmp(line, "size=", 5))    info->size = (off_t)strtoll(line + 5, NULL, 10);
        else if (!strncmp(line, "mode=", 5))    info->mode = (mode_t)strtoul(line + 5, NULL, 8);
        else if (!strncmp(line, "entropy=", 8)) info->entropy = strtod(line + 8, NULL);
        else if (!strncmp(line, "sha256=", 7))  snprintf(info->sha256, sizeof(info->sha256), "%s", line + 7);
        else if (!strncmp(line, "object=", 7))  snprintf(info->object, sizeof(info->object), "%s", line + 7);
        else if (!strncmp(line, "path=", 5) && !exact_path)
            snprintf(info->original_path, sizeof(info->original_path), "%s", line + 5);
        else if (!strncmp(line, "pathhex=", 8)) exact_path = decode_hex_path(line + 8, info->original_path,
                                                                          sizeof(info->original_path));
    }
    free(line);
    fclose(f);

    if (info->original_path[0] != '/' || strlen(info->sha256) != 64 || info->object[0] == '\0') {
        return BACKUP_CORRUPT;
    }
    return BACKUP_SUCCESS;
}

/* Newest version in versions/<id>/, or false if none. */
static bool latest_version(const char *id, backup_info_t *info) {
    char dir[MAX_PATH_LEN];
    if (sub_path(dir, sizeof(dir), "versions", id) != 0) return false;
    size_t n;
    char **names = list_dir(dir, &n);
    bool found = false;
    for (size_t i = n; i > 0 && !found; i--) {
        char p[MAX_PATH_LEN];
        if (path_join(p, sizeof(p), dir, names[i - 1]) == 0 &&
            read_version_file(p, names[i - 1], info) == BACKUP_SUCCESS) {
            found = true;
        }
    }
    free_list(names, n);
    return found;
}

/* Time encoded in a version name (UTC), or 0. */
static time_t name_time(const char *name) {
    const char *last = strrchr(name, '~');
    if (last == NULL) return 0;
    struct tm tm;
    memset(&tm, 0, sizeof(tm));
    if (strptime(last + 1, "%Y%m%dT%H%M%S", &tm) == NULL) return 0;
    return timegm(&tm);
}

/* Apply retention to one file's versions. Returns versions removed. */
static unsigned prune_dir(const char *id) {
    if (backup_retention_paused()) return 0;
    if (store_opts.keep == 0 && store_opts.keep_days == 0) return 0;

    char dir[MAX_PATH_LEN];
    if (sub_path(dir, sizeof(dir), "versions", id) != 0) return 0;
    size_t n;
    char **names = list_dir(dir, &n);
    unsigned removed = 0;
    time_t cutoff = time(NULL) - (time_t)store_opts.keep_days * 86400;

    for (size_t i = 0; i + 1 < n; i++) { /* the newest version is always kept */
        bool too_many = store_opts.keep > 0 && n > store_opts.keep && i < n - store_opts.keep;
        bool too_old = store_opts.keep_days > 0 && name_time(names[i]) < cutoff;
        if (too_many || too_old) {
            char p[MAX_PATH_LEN];
            if (path_join(p, sizeof(p), dir, names[i]) == 0 && unlink(p) == 0) removed++;
        }
    }
    free_list(names, n);
    return removed;
}

/* Open an object for reading; gzread also reads uncompressed files. */
static gzFile open_object(const char *object) {
    char p[MAX_PATH_LEN];
    if (object_path(object, p, sizeof(p)) != 0) return NULL;
    int fd = open(p, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return NULL;
    gzFile gz = gzdopen(fd, "rb");
    if (gz == NULL) close(fd);
    return gz;
}

/* SHA-256 of an object's (decompressed) content. */
static int hash_object(const char *object, char hex[SHA256_HEX_LEN]) {
    gzFile gz = open_object(object);
    if (gz == NULL) return -1;
    sha256_ctx_t ctx;
    sha256_init(&ctx);
    char *buf = safe_malloc(COPY_BUF_SIZE);
    int r, rc = 0;
    while ((r = gzread(gz, buf, COPY_BUF_SIZE)) > 0) sha256_update(&ctx, buf, (size_t)r);
    if (r < 0) rc = -1;
    free(buf);
    if (gzclose(gz) != Z_OK) rc = -1;
    uint8_t d[SHA256_DIGEST_LEN];
    sha256_final(&ctx, d);
    sha256_hex(d, hex);
    return rc;
}

/* ======================================================================== */
/* Open                                                                     */
/* ======================================================================== */

int backup_open(const char *dir, const store_options_t *opts, bool create) {
    if (dir == NULL || copy_string(store_dir, sizeof(store_dir), dir) != 0) return -1;
    if (opts != NULL) store_opts = *opts;
    if (!create) return 0;

    const char *subs[] = { "objects", "versions", "tmp" };
    for (size_t i = 0; i < 3; i++) {
        char p[MAX_PATH_LEN];
        if (sub_path(p, sizeof(p), subs[i], NULL) != 0 || mkdir_p(p, 0700) != 0) {
            fprintf(stderr, "Cannot create %s/%s: %s\n", dir, subs[i], strerror(errno));
            return -1;
        }
    }
    return 0;
}

/* ======================================================================== */
/* Create                                                                   */
/* ======================================================================== */

backup_status_t backup_create(const char *file_path, backup_result_t *res) {
    backup_result_t dummy;
    if (res == NULL) res = &dummy;
    memset(res, 0, sizeof(*res));
    res->prev_entropy = -1.0;
    res->entropy = -1.0;

    if (file_path == NULL || store_dir[0] == '\0') return res->status = BACKUP_ERROR;

    int src = open(file_path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (src < 0) {
        return res->status = (errno == ELOOP ? BACKUP_SKIPPED : status_from_errno(errno));
    }
    struct stat st;
    if (fstat(src, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(src);
        return res->status = BACKUP_SKIPPED;
    }
    res->size = st.st_size;
    if (store_opts.max_file_size > 0 && (unsigned long long)st.st_size > store_opts.max_file_size) {
        close(src);
        return res->status = BACKUP_TOO_LARGE;
    }

    /* Copy into a temp file while hashing, measuring entropy and compressing:
     * one single read of the source file. */
    char tmp[MAX_PATH_LEN];
    if (sub_path(tmp, sizeof(tmp), "tmp", "obj-XXXXXX") != 0) {
        close(src);
        return res->status = BACKUP_ERROR;
    }
    int tfd = mkostemp(tmp, O_CLOEXEC);
    if (tfd < 0) {
        int e = errno;
        close(src);
        return res->status = store_error(e);
    }

    gzFile gz = NULL;
    if (store_opts.compress) {
        int gfd = dup(tfd);
        gz = (gfd >= 0) ? gzdopen(gfd, "wb6") : NULL;
        if (gz == NULL) {
            if (gfd >= 0) close(gfd);
            close(tfd);
            close(src);
            unlink(tmp);
            return res->status = BACKUP_ERROR;
        }
    }

    sha256_ctx_t ctx;
    sha256_init(&ctx);
    unsigned long long hist[256] = {0}, total = 0;
    unsigned char *buf = safe_malloc(COPY_BUF_SIZE);
    int rc = 0, err = 0;
    for (;;) {
        ssize_t r = read_retry(src, buf, COPY_BUF_SIZE);
        if (r < 0) { rc = -1; err = errno; break; }
        if (r == 0) break;
        sha256_update(&ctx, buf, (size_t)r);
        for (ssize_t i = 0; i < r; i++) hist[buf[i]]++;
        total += (unsigned long long)r;
        if (gz != NULL) {
            if (gzwrite(gz, buf, (unsigned)r) != (int)r) { rc = -1; err = ENOSPC; break; }
        } else if (write_all(tfd, buf, (size_t)r) != 0) {
            rc = -1; err = errno; break;
        }
    }
    free(buf);
    close(src);
    if (gz != NULL && gzclose(gz) != Z_OK && rc == 0) { rc = -1; err = ENOSPC; }
    if (rc == 0 && fsync(tfd) != 0) { rc = -1; err = errno; }
    struct stat tst;
    if (rc == 0 && fstat(tfd, &tst) != 0) { rc = -1; err = errno; }
    close(tfd);
    if (rc != 0) {
        unlink(tmp);
        return res->status = store_error(err);
    }

    uint8_t digest[SHA256_DIGEST_LEN];
    sha256_final(&ctx, digest);
    sha256_hex(digest, res->sha256);
    res->entropy = entropy_of(hist, total);

    char id[PATH_ID_LEN + 1];
    snprintf(id, sizeof(id), "%016" PRIx64, fnv1a64(file_path));

    backup_info_t prev;
    if (latest_version(id, &prev)) {
        res->prev_entropy = prev.entropy;
        if (strcmp(prev.sha256, res->sha256) == 0) {
            unlink(tmp);
            return res->status = BACKUP_UNCHANGED;
        }
    }

    /* Store the content under its hash, unless it is already there. */
    char object[96], obj_path[MAX_PATH_LEN], alt_path[MAX_PATH_LEN];
    snprintf(object, sizeof(object), "%s%s", res->sha256, store_opts.compress ? ".gz" : "");
    char alt[96];
    snprintf(alt, sizeof(alt), "%s%s", res->sha256, store_opts.compress ? "" : ".gz");
    if (object_path(object, obj_path, sizeof(obj_path)) != 0 ||
        object_path(alt, alt_path, sizeof(alt_path)) != 0) {
        unlink(tmp);
        return res->status = BACKUP_ERROR;
    }

    if (file_exists(obj_path)) {
        unlink(tmp);
    } else if (file_exists(alt_path)) {
        unlink(tmp);
        memcpy(object, alt, sizeof(object));
    } else {
        char shard[MAX_PATH_LEN];
        copy_string(shard, sizeof(shard), obj_path);
        *strrchr(shard, '/') = '\0';
        if (mkdir_p(shard, 0700) != 0 || chmod(tmp, 0400) != 0 || rename(tmp, obj_path) != 0) {
            int e = errno;
            unlink(tmp);
            return res->status = store_error(e);
        }
        res->stored_bytes = (unsigned long long)tst.st_size;
    }

    /* Write the version record: temp file, then link() under a unique name. */
    char vdir[MAX_PATH_LEN];
    if (sub_path(vdir, sizeof(vdir), "versions", id) != 0 || mkdir_p(vdir, 0700) != 0) {
        return res->status = store_error(errno);
    }
    char vtmp[MAX_PATH_LEN];
    if (sub_path(vtmp, sizeof(vtmp), "tmp", "ver-XXXXXX") != 0) return res->status = BACKUP_ERROR;
    int vfd = mkostemp(vtmp, O_CLOEXEC);
    if (vfd < 0) return res->status = store_error(errno);

    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    /* The record is one "key=value" per line, so a path containing a line
     * break (or other control character) is written readable-but-escaped in
     * path= and exactly, hex-encoded, in pathhex=, which readers prefer. */
    char shown[MAX_PATH_LEN], phex[2 * MAX_PATH_LEN + 1] = "";
    display_name(file_path, shown, sizeof(shown));
    if (has_control_chars(file_path)) {
        static const char hx[] = "0123456789abcdef";
        size_t o = 0;
        for (const unsigned char *q = (const unsigned char *)file_path; *q; q++) {
            phex[o++] = hx[*q >> 4];
            phex[o++] = hx[*q & 15];
        }
        phex[o] = '\0';
    }
    char meta[3 * MAX_PATH_LEN + 512];
    int mlen = snprintf(meta, sizeof(meta),
                        "version=3\ntime=%lld\nsize=%lld\nmode=%o\nsha256=%s\nobject=%s\nentropy=%.4f\npath=%s\n%s%s%s",
                        (long long)now.tv_sec, (long long)st.st_size, (unsigned)(st.st_mode & 07777),
                        res->sha256, object, res->entropy, shown,
                        phex[0] ? "pathhex=" : "", phex, phex[0] ? "\n" : "");
    if (mlen < 0 || (size_t)mlen >= sizeof(meta) || write_all(vfd, meta, (size_t)mlen) != 0 ||
        fchmod(vfd, 0600) != 0 || fsync(vfd) != 0) {
        int e = errno;
        close(vfd);
        unlink(vtmp);
        return res->status = store_error(e);
    }
    close(vfd);

    const char *slash = strrchr(file_path, '/');
    const char *base = slash ? slash + 1 : file_path;
    struct tm utc;
    char stamp[32];
    gmtime_r(&now.tv_sec, &utc);
    strftime(stamp, sizeof(stamp), "%Y%m%dT%H%M%S", &utc);

    /* Control characters in the name would make the backup name impossible
     * to type; show them as '?' (the record keeps the exact path). */
    char safe_base[MAX_BASE_LEN + 1];
    snprintf(safe_base, sizeof(safe_base), "%.*s", MAX_BASE_LEN, base);
    for (char *q = safe_base; *q; q++) {
        if ((unsigned char)*q < 0x20 || *q == 0x7f) *q = '?';
    }
    char prefix[128]; /* base (<=100) + "~" + 16 hex + "~" */
    snprintf(prefix, sizeof(prefix), "%s~%s~", safe_base, id);

    long usec = now.tv_nsec / 1000;
    int linked = -1;
    for (int attempt = 0; attempt < 1000; attempt++) {
        char vpath[MAX_PATH_LEN];
        snprintf(res->name, sizeof(res->name), "%s%s.%06ldZ", prefix, stamp, usec + attempt);
        if (path_join(vpath, sizeof(vpath), vdir, res->name) != 0) break;
        linked = link(vtmp, vpath);
        if (linked == 0 || errno != EEXIST) break;
    }
    int e = errno;
    unlink(vtmp);
    if (linked != 0) return res->status = store_error(e);

    res->pruned = prune_dir(id);
    return res->status = BACKUP_SUCCESS;
}

/* ======================================================================== */
/* Read / restore                                                           */
/* ======================================================================== */

backup_status_t backup_read_info(const char *name, backup_info_t *info) {
    char p[MAX_PATH_LEN];
    if (name == NULL || info == NULL || version_path(name, p, sizeof(p)) != 0) {
        return BACKUP_INVALID_NAME;
    }
    return read_version_file(p, name, info);
}

backup_status_t backup_restore(const char *name, const char *dest, bool force,
                               char *dest_out, size_t dest_out_len) {
    backup_info_t info;
    backup_status_t s = backup_read_info(name, &info);
    if (s != BACKUP_SUCCESS) return s;

    char target[MAX_PATH_LEN];
    if (dest == NULL) {
        copy_string(target, sizeof(target), info.original_path);
    } else {
        if (make_absolute(dest, target, sizeof(target)) != 0) return BACKUP_ERROR;
        size_t dlen = strlen(dest);
        bool want_dir = dlen > 0 && dest[dlen - 1] == '/';   /* "--to newdir/" means a folder */
        if (want_dir || is_directory(target)) {
            char joined[MAX_PATH_LEN];
            if (path_join(joined, sizeof(joined), target, strrchr(info.original_path, '/') + 1) != 0) {
                return BACKUP_ERROR;
            }
            memcpy(target, joined, sizeof(target));
        }
    }

    struct stat st;
    if (lstat(target, &st) == 0 && (S_ISDIR(st.st_mode) || !force)) {
        return BACKUP_DESTINATION_EXISTS;
    }

    char parent[MAX_PATH_LEN];
    copy_string(parent, sizeof(parent), target);
    char *slash = strrchr(parent, '/');
    if (slash == parent) slash[1] = '\0'; else *slash = '\0';
    if (mkdir_p(parent, 0755) != 0) return status_from_errno(errno);

    gzFile gz = open_object(info.object);
    if (gz == NULL) {
        char op[MAX_PATH_LEN];
        bool gone = object_path(info.object, op, sizeof(op)) == 0 && !file_exists(op);
        return gone ? BACKUP_CONTENT_MISSING : BACKUP_CORRUPT;
    }

    /* Temp file in the destination folder ("filemon-restore" names are
     * ignored by the watcher), checked, then rename()d into place. */
    char tmp[MAX_PATH_LEN];
    if (path_join(tmp, sizeof(tmp), parent, ".filemon-restore-XXXXXX") != 0) {
        gzclose(gz);
        return BACKUP_ERROR;
    }
    int out = mkostemp(tmp, O_CLOEXEC);
    if (out < 0) {
        int e = errno;
        gzclose(gz);
        return status_from_errno(e);
    }

    sha256_ctx_t ctx;
    sha256_init(&ctx);
    char *buf = safe_malloc(COPY_BUF_SIZE);
    int r, rc = 0, err = 0;
    while ((r = gzread(gz, buf, COPY_BUF_SIZE)) > 0) {
        sha256_update(&ctx, buf, (size_t)r);
        if (write_all(out, buf, (size_t)r) != 0) { rc = -1; err = errno; break; }
    }
    if (r < 0) { rc = -1; err = EIO; }
    free(buf);
    gzclose(gz);

    char hex[SHA256_HEX_LEN];
    uint8_t d[SHA256_DIGEST_LEN];
    sha256_final(&ctx, d);
    sha256_hex(d, hex);
    bool corrupt = (rc == 0 && strcmp(hex, info.sha256) != 0) || err == EIO;

    if (rc == 0 && !corrupt && fchmod(out, info.mode & 07777) != 0) { rc = -1; err = errno; }
    if (rc == 0 && !corrupt && fsync(out) != 0) { rc = -1; err = errno; }
    if (close(out) != 0 && rc == 0) { rc = -1; err = errno; }
    if (rc == 0 && !corrupt && rename(tmp, target) != 0) { rc = -1; err = errno; }
    if (rc != 0 || corrupt) {
        unlink(tmp);
        return corrupt ? BACKUP_CORRUPT : store_error(err);
    }

    if (dest_out != NULL && dest_out_len > 0) snprintf(dest_out, dest_out_len, "%s", target);
    return BACKUP_SUCCESS;
}

/* ======================================================================== */
/* Walking all versions                                                     */
/* ======================================================================== */

typedef void (*version_cb)(const backup_info_t *info, void *ctx);

/* Call cb for every readable version. Returns the number of unreadable ones. */
static int for_each_version(version_cb cb, void *ctx) {
    char vroot[MAX_PATH_LEN];
    if (sub_path(vroot, sizeof(vroot), "versions", NULL) != 0) return -1;
    size_t nids;
    char **ids = list_dir(vroot, &nids);
    int bad = 0;
    for (size_t i = 0; i < nids; i++) {
        char dir[MAX_PATH_LEN];
        if (path_join(dir, sizeof(dir), vroot, ids[i]) != 0) continue;
        size_t n;
        char **names = list_dir(dir, &n);
        for (size_t j = 0; j < n; j++) {
            char p[MAX_PATH_LEN];
            backup_info_t info;
            if (path_join(p, sizeof(p), dir, names[j]) == 0 &&
                read_version_file(p, names[j], &info) == BACKUP_SUCCESS) {
                cb(&info, ctx);
            } else {
                bad++;
            }
        }
        free_list(names, n);
    }
    free_list(ids, nids);
    return bad;
}

typedef struct {
    backup_info_t *items;
    size_t n, cap;
    const char *filter;
} collect_t;

static void collect_cb(const backup_info_t *info, void *vctx) {
    collect_t *c = vctx;
    if (c->filter != NULL && strcmp(info->original_path, c->filter) != 0) return;
    if (c->n == c->cap) {
        c->cap = c->cap ? c->cap * 2 : 64;
        c->items = safe_realloc(c->items, c->cap * sizeof(*c->items));
    }
    c->items[c->n++] = *info;
}

static int cmp_info(const void *a, const void *b) {
    const backup_info_t *x = a, *y = b;
    int c = strcmp(x->original_path, y->original_path);
    return c != 0 ? c : strcmp(x->name, y->name);
}

static void human_size(unsigned long long size, char *buf, size_t len) {
    const char *units[] = { "B", "KB", "MB", "GB", "TB" };
    double v = (double)size;
    int u = 0;
    while (v >= 1024.0 && u < 4) { v /= 1024.0; u++; }
    if (u == 0) snprintf(buf, len, "%llu B", size);
    else snprintf(buf, len, "%.1f %s", v, units[u]);
}

int backup_list(const char *filter_path) {
    if (!is_directory(store_dir)) {
        printf("No backups yet (backup folder %s does not exist).\n", store_dir);
        return 0;
    }
    collect_t c = { NULL, 0, 0, filter_path };
    for_each_version(collect_cb, &c);

    if (c.n == 0) {
        if (filter_path) printf("No backups found for %s\n", filter_path);
        else printf("No backups found in %s\n", store_dir);
        free(c.items);
        return 0;
    }
    qsort(c.items, c.n, sizeof(*c.items), cmp_info);

    printf("Backups in %s (oldest first for each file):\n", store_dir);
    const char *current = "";
    for (size_t i = 0; i < c.n; i++) {
        if (strcmp(current, c.items[i].original_path) != 0) {
            current = c.items[i].original_path;
            char shown[MAX_PATH_LEN];
            printf("\n%s\n", display_name(current, shown, sizeof(shown)));
        }
        char ts[TIMESTAMP_LEN], sz[32];
        format_timestamp(c.items[i].backup_time, ts, sizeof(ts));
        human_size((unsigned long long)c.items[i].size, sz, sizeof(sz));
        printf("  %s  %10s  %s\n", ts, sz, c.items[i].name);
    }
    printf("\n%zu backup(s). Restore one with: filemon recover <backup-name>\n", c.n);
    free(c.items);
    return (int)c.n;
}

/* ======================================================================== */
/* Verify / GC / prune / stats                                              */
/* ======================================================================== */

typedef struct {
    char **objects;   /* referenced object names (sha + optional .gz), sorted */
    size_t n, cap;
    int missing;
    bool report;
} refs_t;

static void refs_cb(const backup_info_t *info, void *vctx) {
    refs_t *r = vctx;
    char p[MAX_PATH_LEN];
    if (r->report && (object_path(info->object, p, sizeof(p)) != 0 || !file_exists(p))) {
        printf("MISSING  %s: stored content %s is gone\n", info->name, info->object);
        r->missing++;
    }
    if (r->n == r->cap) {
        r->cap = r->cap ? r->cap * 2 : 256;
        r->objects = safe_realloc(r->objects, r->cap * sizeof(*r->objects));
    }
    r->objects[r->n++] = safe_strdup(info->object);
}

typedef void (*object_cb)(const char *object, const char *path, const struct stat *st, void *ctx);

static void for_each_object(object_cb cb, void *ctx) {
    char oroot[MAX_PATH_LEN];
    if (sub_path(oroot, sizeof(oroot), "objects", NULL) != 0) return;
    size_t nshards;
    char **shards = list_dir(oroot, &nshards);
    for (size_t i = 0; i < nshards; i++) {
        char dir[MAX_PATH_LEN];
        if (strlen(shards[i]) != 2 || path_join(dir, sizeof(dir), oroot, shards[i]) != 0) continue;
        size_t n;
        char **files = list_dir(dir, &n);
        for (size_t j = 0; j < n; j++) {
            char p[MAX_PATH_LEN], object[96];
            struct stat st;
            snprintf(object, sizeof(object), "%s%.80s", shards[i], files[j]);
            if (path_join(p, sizeof(p), dir, files[j]) == 0 && lstat(p, &st) == 0 && S_ISREG(st.st_mode)) {
                cb(object, p, &st, ctx);
            }
        }
        free_list(files, n);
        rmdir(dir); /* only succeeds if empty */
    }
    free_list(shards, nshards);
}

typedef struct { int corrupt; size_t checked; } verify_t;

static void verify_cb(const char *object, const char *path, const struct stat *st, void *vctx) {
    (void)path; (void)st;
    verify_t *v = vctx;
    char expected[SHA256_HEX_LEN], actual[SHA256_HEX_LEN];
    snprintf(expected, sizeof(expected), "%.64s", object);
    v->checked++;
    if (hash_object(object, actual) != 0) {
        printf("CORRUPT  object %s cannot be read\n", object);
        v->corrupt++;
    } else if (strcmp(expected, actual) != 0) {
        printf("CORRUPT  object %s does not match its checksum\n", object);
        v->corrupt++;
    }
}

int backup_verify(void) {
    if (!is_directory(store_dir)) {
        printf("No backup store at %s\n", store_dir);
        return 0;
    }
    refs_t refs = { NULL, 0, 0, 0, true };
    int unreadable = for_each_version(refs_cb, &refs);
    if (unreadable > 0) printf("DAMAGED  %d version record(s) cannot be read\n", unreadable);
    verify_t v = { 0, 0 };
    for_each_object(verify_cb, &v);
    free_list(refs.objects, refs.n);

    int problems = refs.missing + v.corrupt + (unreadable > 0 ? unreadable : 0);
    printf("Checked %zu version(s) and %zu stored object(s): %s\n", refs.n, v.checked,
           problems == 0 ? "everything is OK" : "PROBLEMS FOUND");
    return problems;
}

typedef struct {
    refs_t *refs;
    time_t cutoff;
    int removed;
    unsigned long long freed;
} gc_t;

static void gc_cb(const char *object, const char *path, const struct stat *st, void *vctx) {
    gc_t *g = vctx;
    const char *key = object;
    if (bsearch(&key, g->refs->objects, g->refs->n, sizeof(char *), cmp_strings) != NULL) return;
    if (st->st_mtime > g->cutoff) return; /* may belong to a backup in progress */
    if (unlink(path) == 0) {
        g->removed++;
        g->freed += (unsigned long long)st->st_size;
    }
}

int backup_gc(long grace_seconds, unsigned long long *freed) {
    if (freed) *freed = 0;
    if (!is_directory(store_dir)) return 0;

    refs_t refs = { NULL, 0, 0, 0, false };
    if (for_each_version(refs_cb, &refs) > 0) {
        /* Never delete content when some version records can't be read. */
        free_list(refs.objects, refs.n);
        return -1;
    }
    if (refs.n > 1) qsort(refs.objects, refs.n, sizeof(char *), cmp_strings);

    gc_t g = { &refs, time(NULL) - grace_seconds, 0, 0 };
    for_each_object(gc_cb, &g);
    free_list(refs.objects, refs.n);

    /* Leftover temp files from an interrupted backup. */
    char tdir[MAX_PATH_LEN];
    if (sub_path(tdir, sizeof(tdir), "tmp", NULL) == 0) {
        size_t n;
        char **names = list_dir(tdir, &n);
        for (size_t i = 0; i < n; i++) {
            char p[MAX_PATH_LEN];
            struct stat st;
            if (path_join(p, sizeof(p), tdir, names[i]) == 0 && lstat(p, &st) == 0 &&
                st.st_mtime <= g.cutoff && unlink(p) == 0) {
                g.freed += (unsigned long long)st.st_size;
            }
        }
        free_list(names, n);
    }

    if (freed) *freed = g.freed;
    return g.removed;
}

unsigned backup_forget_temp(const char *old_path, const char *new_sha256, long window_seconds) {
    if (old_path == NULL || new_sha256 == NULL || backup_retention_paused()) return 0;
    char id[PATH_ID_LEN + 1], dir[MAX_PATH_LEN];
    snprintf(id, sizeof(id), "%016" PRIx64, fnv1a64(old_path));
    if (sub_path(dir, sizeof(dir), "versions", id) != 0) return 0;

    size_t n;
    char **names = list_dir(dir, &n);
    if (n == 0) {
        free_list(names, n);
        return 0;
    }
    time_t cutoff = time(NULL) - window_seconds;
    bool temp = true;
    for (size_t i = 0; i < n && temp; i++) {
        char p[MAX_PATH_LEN];
        backup_info_t info;
        temp = path_join(p, sizeof(p), dir, names[i]) == 0 &&
               read_version_file(p, names[i], &info) == BACKUP_SUCCESS &&
               strcmp(info.original_path, old_path) == 0 &&   /* not an id collision */
               info.backup_time >= cutoff &&
               (i + 1 < n || strcmp(info.sha256, new_sha256) == 0);
    }
    unsigned removed = 0;
    for (size_t i = 0; i < n && temp; i++) {
        char p[MAX_PATH_LEN];
        if (path_join(p, sizeof(p), dir, names[i]) == 0 && unlink(p) == 0) removed++;
    }
    if (temp) rmdir(dir);
    free_list(names, n);
    return removed;
}

unsigned backup_prune_all(void) {
    char vroot[MAX_PATH_LEN];
    if (sub_path(vroot, sizeof(vroot), "versions", NULL) != 0) return 0;
    size_t n;
    char **ids = list_dir(vroot, &n);
    unsigned removed = 0;
    for (size_t i = 0; i < n; i++) removed += prune_dir(ids[i]);
    free_list(ids, n);
    return removed;
}

typedef struct {
    size_t versions;
    unsigned long long logical;
    time_t oldest, newest;
    collect_t per_file;   /* reused: one entry per file with size = version count */
} stats_t;

static void stats_cb(const backup_info_t *info, void *vctx) {
    stats_t *s = vctx;
    s->versions++;
    s->logical += (unsigned long long)info->size;
    if (s->oldest == 0 || info->backup_time < s->oldest) s->oldest = info->backup_time;
    if (info->backup_time > s->newest) s->newest = info->backup_time;

    collect_t *c = &s->per_file;
    /* versions of one file are visited consecutively (same directory) */
    if (c->n > 0 && strcmp(c->items[c->n - 1].original_path, info->original_path) == 0) {
        c->items[c->n - 1].size++;
        return;
    }
    collect_cb(info, c);
    c->items[c->n - 1].size = 1;
}

typedef struct { size_t count; unsigned long long bytes; } objstats_t;

static void objstats_cb(const char *object, const char *path, const struct stat *st, void *vctx) {
    (void)object; (void)path;
    objstats_t *o = vctx;
    o->count++;
    o->bytes += (unsigned long long)st->st_size;
}

static int cmp_count_desc(const void *a, const void *b) {
    const backup_info_t *x = a, *y = b;
    if (x->size != y->size) return x->size < y->size ? 1 : -1;
    return strcmp(x->original_path, y->original_path);
}

int backup_stats(void) {
    stats_t s;
    memset(&s, 0, sizeof(s));
    objstats_t o = { 0, 0 };
    if (is_directory(store_dir)) {
        for_each_version(stats_cb, &s);
        for_each_object(objstats_cb, &o);
    }

    char logical[32], stored[32];
    human_size(s.logical, logical, sizeof(logical));
    human_size(o.bytes, stored, sizeof(stored));

    printf("Backup store:     %s\n", store_dir);
    printf("Files protected:  %zu\n", s.per_file.n);
    printf("Versions:         %zu\n", s.versions);
    printf("Stored objects:   %zu\n", o.count);
    printf("Size of versions: %s\n", logical);
    printf("Space used:       %s", stored);
    if (s.logical > 0 && o.bytes > 0) {
        printf("  (%.0f%% saved by de-duplication and compression)",
               100.0 * (1.0 - (double)o.bytes / (double)s.logical) > 0
                   ? 100.0 * (1.0 - (double)o.bytes / (double)s.logical) : 0.0);
    }
    printf("\n");
    if (s.versions > 0) {
        char a[TIMESTAMP_LEN], b[TIMESTAMP_LEN];
        format_timestamp(s.oldest, a, sizeof(a));
        format_timestamp(s.newest, b, sizeof(b));
        printf("Oldest version:   %s\n", a);
        printf("Newest version:   %s\n", b);
    }

    char reason[512];
    time_t when;
    if (backup_alert_get(reason, sizeof(reason), &when)) {
        char ts[TIMESTAMP_LEN];
        format_timestamp(when, ts, sizeof(ts));
        printf("ALERT:            %s (since %s)%s\n", reason, ts,
               backup_retention_paused() ? " - old versions are being kept" : "");
    } else {
        printf("Alerts:           none\n");
    }

    if (s.per_file.n > 0) {
        qsort(s.per_file.items, s.per_file.n, sizeof(backup_info_t), cmp_count_desc);
        printf("\nMost-changed files:\n");
        for (size_t i = 0; i < s.per_file.n && i < 5; i++) {
            char shown[MAX_PATH_LEN];
            printf("  %4lld  %s\n", (long long)s.per_file.items[i].size,
                   display_name(s.per_file.items[i].original_path, shown, sizeof(shown)));
        }
    }
    free(s.per_file.items);
    return 0;
}

/* ======================================================================== */
/* Alert flag                                                               */
/* ======================================================================== */

int backup_alert_set(const char *reason) {
    char p[MAX_PATH_LEN], tmp[MAX_PATH_LEN];
    if (sub_path(p, sizeof(p), "ALERT", NULL) != 0 || sub_path(tmp, sizeof(tmp), "tmp", "alert-XXXXXX") != 0) {
        return -1;
    }
    int fd = mkostemp(tmp, O_CLOEXEC);
    if (fd < 0) return -1;
    char buf[1024];
    int n = snprintf(buf, sizeof(buf), "time=%lld\nreason=%s\n", (long long)time(NULL), reason);
    if (n < 0 || (size_t)n >= sizeof(buf)) n = (int)sizeof(buf) - 1;
    int rc = write_all(fd, buf, (size_t)n);
    close(fd);
    if (rc != 0 || rename(tmp, p) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

bool backup_alert_get(char *reason, size_t reason_len, time_t *when) {
    char p[MAX_PATH_LEN];
    if (sub_path(p, sizeof(p), "ALERT", NULL) != 0) return false;
    FILE *f = fopen(p, "re");
    if (f == NULL) return false;
    if (reason && reason_len) reason[0] = '\0';
    if (when) *when = 0;
    char *line = NULL;
    size_t cap = 0;
    ssize_t n;
    while ((n = getline(&line, &cap, f)) > 0) {
        if (line[n - 1] == '\n') line[n - 1] = '\0';
        if (!strncmp(line, "time=", 5) && when) *when = (time_t)strtoll(line + 5, NULL, 10);
        if (!strncmp(line, "reason=", 7) && reason) snprintf(reason, reason_len, "%s", line + 7);
    }
    free(line);
    fclose(f);
    return true;
}

int backup_alert_clear(void) {
    char p[MAX_PATH_LEN];
    if (sub_path(p, sizeof(p), "ALERT", NULL) != 0) return -1;
    if (unlink(p) != 0 && errno != ENOENT) return -1;
    return 0;
}

bool backup_retention_paused(void) {
    time_t when;
    if (store_opts.alert_hold_hours == 0 || !backup_alert_get(NULL, 0, &when)) return false;
    return time(NULL) - when < (time_t)store_opts.alert_hold_hours * 3600;
}

const char *backup_status_str(backup_status_t status) {
    switch (status) {
        case BACKUP_SUCCESS:            return "success";
        case BACKUP_UNCHANGED:          return "unchanged since last backup";
        case BACKUP_SKIPPED:            return "not a regular file";
        case BACKUP_TOO_LARGE:          return "larger than max_file_size";
        case BACKUP_FILE_NOT_FOUND:     return "not found";
        case BACKUP_PERMISSION_DENIED:  return "permission denied";
        case BACKUP_DISK_FULL:          return "disk full";
        case BACKUP_INVALID_NAME:       return "invalid backup name";
        case BACKUP_DESTINATION_EXISTS: return "destination already exists";
        case BACKUP_CORRUPT:            return "stored copy is damaged (checksum mismatch)";
        case BACKUP_CONTENT_MISSING:    return "stored content is missing";
        default:                        return "error";
    }
}
